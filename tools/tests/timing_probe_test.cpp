// Timing probes for F-107 (cOPIA: a scene CV sent on a clock) and F-110 (dTrOY / bordL: CVs read live against the
// clock), in Rack's engine without a window, cables one sample each as in pattern_sync_test.cpp. It only measures.
//   python tools/tests/timing_probe_test.py        (after make dist)
#define main ps_main
#include "pattern_sync_test.cpp"
#undef main

static int sceneOf(engine::Module *m) {
	json_t *root = m->dataToJson();
	const int s = (int)json_integer_value(json_object_get(root, "scene"));
	json_decref(root);
	return s;
}

// cOPIA, quantize to the bar (16 clocks at 4 PPQN, 4 beats): the scene CV (scene 2) rises `delay` frames after clock
// 16 (the bar). Returns how many frames after clock 16 the scene changed (-1: not within 3 bars).
static int copiaLag(int first, int delay, int period) {
	Rig rig(48000.f);
	engine::Module *m = rig.add("COPIA");
	const int clk = findInput(m, "Clock"), scn = findInput(m, "Scene");
	m->inputs[clk].channels = 1;
	m->inputs[scn].channels = 1;
	Clock clock(period, 48000.f, first);
	const int64_t bar = clock.edge(16), end = clock.edge(64);
	int64_t changed = -1;
	for (int64_t f = 0; f < end && changed < 0; f++) {
		m->inputs[clk].setVoltage(clock.at(f));
		m->inputs[scn].setVoltage(f >= bar + delay ? 1.5f : 0.f);
		rig.step();
		if (f % 32 == 31 && sceneOf(m) == 1)
			changed = f;
	}
	return changed < 0 ? -1 : (int)(changed - bar);
}

static void probeCopia() {
	for (int period : {150, 601}) {
		for (int delay : {0, 1, 4}) {
			int worst = 0, late = 0, n = 0;
			for (int first = 40; first < 40 + 32; first++) {
				const int lag = copiaLag(first, delay, period);
				n++;
				if (lag < 0 || lag >= 64) { late++; if (lag > worst || lag < 0) worst = lag; }
			}
			std::printf("cOPIA period %d, scene CV %d frame(s) after the bar clock: %d of %d block alignments change a bar late (lag %d)\n", period, delay, late, n, worst);
			std::fflush(stdout);
		}
	}
}

// dTrOY / bordL with a pattern cable: the clock heard kPatternLead late; TRANSPOSE (a cable: 1 frame after the clock)
// is read live. Frames after clock k: gate edges and the pitch jump.
static void probeMetro(const char *slug) {
	Rig rig(48000.f);
	engine::Module *m = rig.add(slug);
	json_t *root = m->dataToJson();
	json_object_set_new(root, "running", json_true());
	m->dataFromJson(root);
	json_decref(root);
	const int clk = findInput(m, "External clock"), tr = findInput(m, "Transpose"), pat = findInput(m, "Played pattern");
	const int gate = findOutput(m, "Gate"), pitch = findOutput(m, "Pitch (1V/oct)");
	for (int i : {clk, tr, pat})
		m->inputs[i].channels = 1;
	Clock clock(600, 48000.f, 64);
	const int K = 6;
	float lastG = 0.f, lastP = 0.f;
	for (int64_t f = 0; f < clock.edge(K + 2); f++) {
		m->inputs[clk].setVoltage(clock.at(f));
		m->inputs[tr].setVoltage(f > clock.edge(K) ? 1.f : 0.f);   // a cable: one frame behind the clock
		rig.step();
		const float g = m->outputs[gate].getVoltage(), p = m->outputs[pitch].getVoltage();
		const int64_t rel = f - clock.edge(K);
		if (rel > -300 && (g > 5.f) != (lastG > 5.f))
			std::printf("%s: gate %s %lld frames after clock %d\n", slug, g > 5.f ? "up" : "down", (long long)rel, K);
		if (rel > -300 && std::fabs(p - lastP) > 0.5f)
			std::printf("%s: pitch jumps %.2f -> %.2f %lld frames after clock %d\n", slug, lastP, p, (long long)rel, K);
		lastG = g;
		lastP = p;
	}
	std::fflush(stdout);
}

#include <intrin.h>
// cOPIA's per-frame cost, scene CV patched or not: the minimum of 9 runs (BENCH=1)
static void benchCopia() {
	for (int patched = 0; patched < 2; patched++) {
		Rig rig(48000.f);
		engine::Module *m = rig.add("COPIA");
		const int clk = findInput(m, "Clock"), scn = findInput(m, "Scene");
		m->inputs[clk].channels = 1;
		if (patched)
			m->inputs[scn].channels = 1;
		Clock clock(150, 48000.f, 64);
		engine::Module::ProcessArgs args;
		args.sampleRate = 48000.f;
		args.sampleTime = 1.f / 48000.f;
		unsigned long long best = ~0ull;
		for (int run = 0; run < 9; run++) {
			const unsigned long long t0 = __rdtsc();
			for (int f = 0; f < 96000; f++) {
				m->inputs[clk].setVoltage(clock.at(f));
				m->process(args);
			}
			best = std::min(best, __rdtsc() - t0);
		}
		std::printf("BENCH cOPIA scene %s: %.2f cycles/frame\n", patched ? "patched" : "unpatched", (double)best / 96000.0);
	}
	std::fflush(stdout);
}

int main(int argc, char **argv) {
	if (argc < 3)
		return 2;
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
	if (!plugin::getPlugin("Bidoo"))
		return 2;
	if (std::getenv("BENCH")) { benchCopia(); std::_Exit(0); }
	probeCopia();
	probeMetro("dTrOY");
	probeMetro("bordL");
	std::_Exit(0);
}
