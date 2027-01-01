// Every Bidoo module in Rack's own engine, without a window: run with random knobs and random signals on every input
// (mono and polyphonic, audio, gates, CV), the patch data round trip (toJson, fromJson, toJson again: the same), and
// damaged patch data (each key of the module's data missing, null, of the wrong type, huge or negative, also with the
// data's switches on), each loaded into a fresh module that then runs. A crash stops the program; its last line names
// the module and the step. Outputs must stay finite and under 50 V. Some modules have checks of their own (cOPIA's
// old patches and its RAND/MUTATE, fREIN's tape).
//
// Build (MSYS2 MINGW64 or with C:/msys64/mingw64/bin on PATH), from the plugin folder:
//   g++ -std=c++17 -O1 -D_USE_MATH_DEFINES -I G:/Rack-SDK/include -I G:/Rack-SDK/dep/include tools/tests/module_harness.cpp
//       -L G:/Rack-SDK -lRack -o <dir>/module_harness.exe
// Run: python tools/tests/module_harness.py (makes a user folder with the packaged plugin, runs it with Rack Pro's
// libRack.dll), or by hand:
//   module_harness.exe <user folder holding plugins-win-x64/Bidoo-x.y.z-win-x64.vcvplugin> [model slug ...]
// The harness starts Rack itself, so it calls functions rack.hpp forbids plugins (PRIVATE): it includes Rack's
// headers one by one, as Rack's own sources do, where PRIVATE is empty.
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
#include <random>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <map>
#include <set>

using namespace rack;

static int failures = 0;
static int64_t frame = 0;   // the engine frame passed to process()
static std::mt19937 rng(12345);

static float uni(float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); }
static int pick(int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); }

static void step(const char *model, const char *what) {
	std::printf("%-14s %s\n", model, what);
	std::fflush(stdout);
}

#define FAIL(...) do { failures++; std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); std::fflush(stdout); } while (0)

// what each input carries during a run
struct Feed {
	int kind = 0;       // 0 audio noise, 1 gate, 2 slow CV, 3 saw
	int channels = 1;
	float rate = 1.f;   // Hz, for gates, CV and saws
	float phase = 0.f;
};

static void randomFeeds(engine::Module *m, std::vector<Feed> &feeds) {
	feeds.assign(m->inputs.size(), Feed());
	for (Feed &f : feeds) {
		f.kind = pick(4);
		f.channels = pick(4) == 0 ? 1 + pick(16) : 1;
		f.rate = f.kind == 1 ? uni(0.5f, 20.f) : f.kind == 2 ? uni(0.05f, 3.f) : uni(30.f, 600.f);
		if (pick(5) == 0)
			f.channels = 0;   // left unpatched
	}
}

static void feedInputs(engine::Module *m, std::vector<Feed> &feeds, int frames, float sampleRate) {
	for (size_t i = 0; i < m->inputs.size(); i++) {
		Feed &f = feeds[i];
		engine::Input &in = m->inputs[i];
		// the cable's channels, set directly: setChannels() keeps an unpatched port at 0 (unpatched to the module)
		in.channels = f.channels;
		f.phase += f.rate * frames / sampleRate;
		f.phase -= std::floor(f.phase);
		for (int c = 0; c < f.channels; c++) {
			float v = 0.f;
			switch (f.kind) {
				case 0: v = uni(-5.f, 5.f); break;
				case 1: v = std::fmod(f.phase + 0.13f * c, 1.f) < 0.5f ? 10.f : 0.f; break;
				case 2: v = 5.f * std::sin(2.f * M_PI * (f.phase + 0.1f * c)); break;
				case 3: v = 10.f * std::fmod(f.phase + 0.07f * c, 1.f) - 5.f; break;
			}
			in.setVoltage(v, c);
		}
	}
}

// runs `blocks` blocks of 32 frames, checking the outputs after each
static bool run(engine::Module *m, const char *model, int blocks, bool moveKnobs) {
	std::vector<Feed> feeds;
	randomFeeds(m, feeds);
	const float sr = APP->engine->getSampleRate();
	for (int b = 0; b < blocks; b++) {
		if (moveKnobs && b % 64 == 0) {
			for (size_t p = 0; p < m->params.size(); p++) {
				engine::ParamQuantity *q = m->paramQuantities[p];
				if (q && pick(3) == 0) {
					float v = uni(q->getMinValue(), q->getMaxValue());
					if (q->snapEnabled)
						v = std::round(v);
					m->params[p].setValue(v);
				}
			}
			randomFeeds(m, feeds);
		}
		feedInputs(m, feeds, 32, sr);
		// process() frame by frame, as the engine does: Rack Pro's stepBlock checks state only its own launcher sets
		engine::Module::ProcessArgs args;
		args.sampleRate = sr;
		args.sampleTime = 1.f / sr;
		for (int i = 0; i < 32; i++) {
			args.frame = frame++;
			m->process(args);
		}
		for (size_t o = 0; o < m->outputs.size(); o++) {
			engine::Output &out = m->outputs[o];
			for (int c = 0; c < out.getChannels(); c++) {
				const float v = out.getVoltage(c);
				if (!std::isfinite(v) || std::fabs(v) > 50.f) {
					FAIL("%s: output %d channel %d = %g after %d frames", model, (int)o, c, v, (b + 1) * 32);
					return false;
				}
			}
		}
	}
	return true;
}

static engine::Module *fresh(plugin::Model *model) {
	engine::Module *m = model->createModule();
	APP->engine->addModule(m);
	// every output patched, as a cable does (modules skip their work for an unpatched output); the module sets the count
	for (engine::Output &out : m->outputs)
		out.channels = 1;
	return m;
}

static void drop(engine::Module *m) {
	APP->engine->removeModule(m);
	delete m;
}

static json_t *dataOf(engine::Module *m) {
	json_t *j = m->toJson();
	json_t *d = json_object_get(j, "data");
	json_t *copy = d ? json_deep_copy(d) : json_object();
	json_decref(j);
	return copy;
}

static std::string dump(json_t *j) {
	char *s = json_dumps(j, JSON_SORT_KEYS | JSON_COMPACT | JSON_REAL_PRECISION(9));
	std::string out = s ? s : "";
	free(s);
	return out;
}

// Params a patch does not keep on purpose, set by dataFromJson whatever was saved: {model, {param id, value}}
static const std::map<std::string, std::map<int, float>> kNotKept = {
	{"REI", {{2, 0.f}}},        // FREEZE opens off: a held empty reverb would be silence (REI::dataFromJson)
	{"REGISTRE", {{2, 0.f}}},   // HOLD opens off: the patch's edits are committed on load (REGISTRE::dataFromJson)
};

// toJson -> text -> fromJson into a new module -> toJson: params and data the same
static void roundTrip(plugin::Model *model) {
	const char *slug = model->slug.c_str();
	step(slug, "round trip");
	engine::Module *a = fresh(model);
	// knobs and switches at random; not the buttons (Rack doesn't randomize them either): a momentary button left
	// pressed is not a state a patch keeps
	for (size_t p = 0; p < a->params.size(); p++) {
		engine::ParamQuantity *q = a->paramQuantities[p];
		if (q && q->randomizeEnabled) {
			float v = uni(q->getMinValue(), q->getMaxValue());
			a->params[p].setValue(q->snapEnabled ? std::round(v) : v);
		}
	}
	run(a, slug, 64, false);
	auto notKept = kNotKept.find(model->slug);
	if (notKept != kNotKept.end())
		for (auto &p : notKept->second)
			a->params[p.first].setValue(p.second);
	json_t *ja = a->toJson();
	std::string text = dump(ja);
	json_t *loaded = json_loads(text.c_str(), 0, NULL);
	engine::Module *b = fresh(model);
	b->fromJson(loaded);
	json_t *jb = b->toJson();
	for (const char *key : {"params", "data"}) {
		std::string sa = dump(json_object_get(ja, key)), sb = dump(json_object_get(jb, key));
		if (sa != sb) {
			FAIL("%s: %s differ after a round trip", slug, key);
			// the first keys that differ
			json_t *da = json_object_get(ja, key), *db = json_object_get(jb, key);
			if (json_is_object(da) && json_is_object(db)) {
				const char *k;
				json_t *v;
				int shown = 0;
				json_object_foreach(da, k, v) {
					json_t *w = json_object_get(db, k);
					if (!w || dump(v) != dump(w)) {
						std::printf("     %s: %.120s  ->  %.120s\n", k, dump(v).c_str(), w ? dump(w).c_str() : "(missing)");
						if (++shown == 6)
							break;
					}
				}
			}
			else if (json_is_array(da) && json_is_array(db)) {
				// params: the ids that changed, with their names
				int shown = 0;
				for (size_t i = 0; i < std::min(json_array_size(da), json_array_size(db)) && shown < 8; i++) {
					json_t *x = json_array_get(da, i), *y = json_array_get(db, i);
					if (dump(x) != dump(y)) {
						const int id = json_integer_value(json_object_get(x, "id"));
						engine::ParamQuantity *q = id >= 0 && id < (int)b->paramQuantities.size() ? b->paramQuantities[id] : NULL;
						std::printf("     param %d (%s): %g -> %g\n", id, q ? q->getLabel().c_str() : "?",
							json_number_value(json_object_get(x, "value")), json_number_value(json_object_get(y, "value")));
						shown++;
					}
				}
			}
			else
				std::printf("     %.200s\n     %.200s\n", sa.c_str(), sb.c_str());
		}
	}
	json_decref(ja);
	json_decref(jb);
	json_decref(loaded);
	drop(a);
	drop(b);
}

// one damaged copy of the module's data loaded into a fresh module, which then runs
static void loadDamaged(plugin::Model *model, json_t *data, const std::string &what) {
	const char *slug = model->slug.c_str();
	step(slug, what.c_str());
	engine::Module *m = fresh(model);
	json_t *j = m->toJson();
	json_object_set(j, "data", data);
	m->fromJson(j);
	json_decref(j);
	run(m, slug, 64, true);
	drop(m);
}

static void damaged(plugin::Model *model) {
	engine::Module *m = fresh(model);
	run(m, model->slug.c_str(), 16, false);
	json_t *data = dataOf(m);
	drop(m);

	json_t *empty = json_object();
	loadDamaged(model, empty, "data {}");
	json_decref(empty);

	const char *key;
	json_t *value;
	std::vector<std::string> keys;
	json_object_foreach(data, key, value)
		keys.push_back(key);
	for (const std::string &k : keys) {
		std::vector<std::pair<std::string, json_t *>> variants = {
			{"missing", NULL},
			{"null", json_null()},
			{"a string", json_string("garbage")},
			{"an empty string", json_string("")},
			{"2^31-1", json_integer(2147483647)},
			{"-2^31", json_integer(-2147483647 - 1)},
			{"1e30", json_real(1e30)},
			{"-1.5", json_real(-1.5)},
			{"true", json_true()},
			{"[]", json_array()},
			{"{}", json_object()},
			{"[1, 2, 3]", json_pack("[iii]", 1, 2, 3)},
		};
		for (auto &v : variants) {
			json_t *d = json_deep_copy(data);
			if (v.second)
				json_object_set_new(d, k.c_str(), v.second);
			else
				json_object_del(d, k.c_str());
			loadDamaged(model, d, "data." + k + " " + v.first);
			json_decref(d);
		}
		// an array or object: each of its items damaged in turn (the first 3)
		json_t *inner = json_object_get(data, k.c_str());
		if (json_is_array(inner) && json_array_size(inner) > 0) {
			for (size_t i = 0; i < std::min<size_t>(3, json_array_size(inner)); i++)
				for (int t = 0; t < 3; t++) {
					json_t *d = json_deep_copy(data);
					json_t *arr = json_object_get(d, k.c_str());
					json_array_set_new(arr, i, t == 0 ? json_string("garbage") : t == 1 ? json_integer(-2147483647 - 1) : json_null());
					loadDamaged(model, d, "data." + k + "[" + std::to_string(i) + "] damaged");
					json_decref(d);
				}
			json_t *d = json_deep_copy(data);
			json_array_clear(json_object_get(d, k.c_str()));
			loadDamaged(model, d, "data." + k + " emptied");
			json_decref(d);
		}
		if (json_is_object(inner)) {
			const char *ik;
			json_t *iv;
			std::vector<std::string> ikeys;
			json_object_foreach(inner, ik, iv)
				ikeys.push_back(ik);
			for (size_t i = 0; i < std::min<size_t>(4, ikeys.size()); i++) {
				json_t *d = json_deep_copy(data);
				json_object_set_new(json_object_get(d, k.c_str()), ikeys[i].c_str(), json_string("garbage"));
				loadDamaged(model, d, "data." + k + "." + ikeys[i] + " a string");
				json_decref(d);
			}
		}
	}
	// every key a string at once
	json_t *d = json_deep_copy(data);
	for (const std::string &k : keys)
		json_object_set_new(d, k.c_str(), json_string("garbage"));
	loadDamaged(model, d, "every key a string");
	json_decref(d);
	// the data's switches (its false booleans) on, then each other key damaged: a key a switch makes the module read
	// (cANARd's fileName, read when inPatch is true)
	json_t *on = json_deep_copy(data);
	bool flipped = false;
	for (const std::string &k : keys)
		if (json_is_false(json_object_get(on, k.c_str()))) {
			json_object_set_new(on, k.c_str(), json_true());
			flipped = true;
		}
	if (flipped)
		for (const std::string &k : keys) {
			if (json_is_true(json_object_get(on, k.c_str())))
				continue;
			const std::pair<const char *, json_t *> variants[] = {
				{"missing", NULL}, {"null", json_null()}, {"2^31-1", json_integer(2147483647)}, {"true", json_true()},
				{"[]", json_array()}, {"{}", json_object()},
			};
			for (auto &v : variants) {
				json_t *dd = json_deep_copy(on);
				if (v.second)
					json_object_set_new(dd, k.c_str(), v.second);
				else
					json_object_del(dd, k.c_str());
				loadDamaged(model, dd, std::string("switches on, data.") + k + " " + v.first);
				json_decref(dd);
			}
		}
	json_decref(on);
	json_decref(data);
}

// fREIN's tape: what a break or a start plays comes only from what it recorded since. Each check first runs a
// whole break and start on a loud input, which leaves 5 V on the tape, then plays silence: every output of the
// next break must be exactly 0. (a) the next break's first milliseconds, whose interpolation read ahead of the
// write head into the old run (F-1560); (b) a second channel that arrives during the next break, whose tape was
// read where this break never recorded it.
static void freinTape(plugin::Model *model) {
	step("FREIN", "tape: nothing from the run before");
	enum { TRIG_INPUT = 1, START_INPUT = 2, INPUT = 0, SPEED_PARAM = 2 };
	const float sr = APP->engine->getSampleRate();
	for (int arrive = 0; arrive < 2; arrive++) {
		engine::Module *m = fresh(model);
		m->params[SPEED_PARAM].setValue(0.5f);   // 0.5 s breaks and starts
		engine::Input &in = m->inputs[INPUT], &trig = m->inputs[TRIG_INPUT], &start = m->inputs[START_INPUT];
		trig.channels = start.channels = 1;
		engine::Module::ProcessArgs args;
		args.sampleRate = sr;
		args.sampleTime = 1.f / sr;
		float worst = 0.f;
		int worstAt = -1, worstChannel = 0;
		// `channels` from frame `from` on, one before
		auto runFor = [&](float seconds, int channels, float volts, bool check, int from) {
			const int n = (int)(seconds * sr);
			for (int i = 0; i < n; i++) {
				const int c = i >= from ? channels : 1;
				in.channels = c;
				for (int k = 0; k < c; k++)
					in.setVoltage(volts, k);
				args.frame = frame++;
				m->process(args);
				trig.setVoltage(0.f);
				start.setVoltage(0.f);
				if (check)
					for (int k = 0; k < m->outputs[0].getChannels(); k++)
						if (std::fabs(m->outputs[0].getVoltage(k)) > worst) {
							worst = std::fabs(m->outputs[0].getVoltage(k));
							worstAt = i;
							worstChannel = k;
						}
			}
		};
		// a loud run on 2 channels: break, stopped, start, back to the input (the triggers low first: Rack's Schmitt
		// triggers start high)
		runFor(0.01f, 2, 5.f, false, 0);
		trig.setVoltage(10.f);
		runFor(0.6f, 2, 5.f, false, 0);
		const bool stopped = m->lights[0].getBrightness() == 1.f;   // red: stopped
		start.setVoltage(10.f);
		runFor(0.7f, 2, 5.f, false, 0);
		if (!stopped || m->lights[1].getBrightness() != 1.f)        // green: playing the input again
			FAIL("FREIN: the loud break and start did not run");
		// silence on 1 channel, then a break; (b) a second channel arrives 0.1 s into it
		runFor(0.1f, 1, 0.f, false, 0);
		trig.setVoltage(10.f);
		runFor(0.4f, arrive ? 2 : 1, 0.f, true, arrive ? (int)(0.1f * sr) : 0);
		if (worst > 1e-6f)
			FAIL("FREIN: %s: the break plays %g V of the run before (channel %d, %.2f ms into it)",
				arrive ? "a channel added during a break" : "silence on the input", worst, worstChannel + 1, 1000.f * worstAt / sr);
		drop(m);
	}
}

// fREIN's tape and one NaN at the input during a break: the tape records it, and the slow read (64 taps under
// 0.9x) would play it back for hundreds of samples. The NaN at 0.2 s of tape, which the head reads at about 0.45x
// (the speed falls in a straight line: the head ends at 0.25 s). Nothing non-finite comes out of the break or the stop.
static void freinTapeNan(plugin::Model *model) {
	step("FREIN", "tape: a NaN in a break plays as 0");
	enum { TRIG_INPUT = 1, INPUT = 0, SPEED_PARAM = 2 };
	const float sr = APP->engine->getSampleRate();
	engine::Module *m = fresh(model);
	m->params[SPEED_PARAM].setValue(0.5f);   // a 0.5 s break
	engine::Input &in = m->inputs[INPUT], &trig = m->inputs[TRIG_INPUT];
	in.channels = trig.channels = 1;
	engine::Module::ProcessArgs args;
	args.sampleRate = sr;
	args.sampleTime = 1.f / sr;
	int bad = 0;
	const int n = (int)(0.8f * sr), nanAt = (int)(0.01f * sr) + (int)(0.2f * sr);
	for (int i = 0; i < n; i++) {
		trig.setVoltage(i >= (int)(0.01f * sr) && i < (int)(0.01f * sr) + 10 ? 10.f : 0.f);   // low first
		in.setVoltage(i == nanAt ? NAN : std::sin(0.05f * i));
		args.frame = frame++;
		m->process(args);
		if (i > nanAt && !std::isfinite(m->outputs[0].getVoltage(0)))
			bad++;
	}
	if (m->lights[0].getBrightness() != 1.f)   // red: stopped
		FAIL("FREIN: the break did not run");
	if (bad)
		FAIL("FREIN: one NaN in a break comes out as %d non-finite samples", bad);
	drop(m);
}

// fREIN's break between 0.965x and 0.9x (F-2151): the tape read keeps the images of the top of the band out.
// A 5 V sine at 0.40 of the sample rate and a 3 s break: the tone plays at 0.36 to 0.39 of the rate, its image
// (Hermite let it through about 10 dB down) at 0.42 to 0.46. A high-pass between the two (255-tap Kaiser,
// 100 dB) keeps the images: they must be 60 dB under the tone.
static void freinImages(plugin::Model *model) {
	step("FREIN", "break from 0.97x to 0.9x: no images");
	enum { TRIG_INPUT = 1, INPUT = 0, SPEED_PARAM = 2 };
	const float sr = APP->engine->getSampleRate();
	const double T = 3.0;
	engine::Module *m = fresh(model);
	m->params[SPEED_PARAM].setValue((float)T);
	engine::Input &in = m->inputs[INPUT], &trig = m->inputs[TRIG_INPUT];
	in.channels = trig.channels = 1;
	engine::Module::ProcessArgs args;
	args.sampleRate = sr;
	args.sampleTime = 1.f / sr;
	const int pre = (int)(0.01f * sr), a = (int)(0.035 * T * sr), b = (int)(0.1 * T * sr);
	std::vector<double> y;
	for (int i = 0; i < pre + b; i++) {
		trig.setVoltage(i >= pre && i < pre + 10 ? 10.f : 0.f);   // low first
		in.setVoltage((float)(5.0 * std::sin(2.0 * M_PI * std::fmod(0.40 * i, 1.0))));
		args.frame = frame++;
		m->process(args);
		if (i >= pre + a)
			y.push_back(m->outputs[0].getVoltage(0));
	}
	const int L = 255, M = L / 2;
	const double fc = 0.405, beta = 0.1102 * (100.0 - 8.7);
	auto i0 = [](double x) {
		double s = 1.0, t = 1.0;
		for (int k = 1; k < 50; k++) {
			t *= (x / (2 * k)) * (x / (2 * k));
			s += t;
		}
		return s;
	};
	std::vector<double> h(L);
	for (int k = 0; k < L; k++) {
		const int d = k - M;
		const double lp = d == 0 ? 2.0 * fc : std::sin(2.0 * M_PI * fc * d) / (M_PI * d), r = (double)d / M;
		h[k] = ((d == 0 ? 1.0 : 0.0) - lp) * i0(beta * std::sqrt(1.0 - r * r)) / i0(beta);
	}
	double high = 0.0, all = 0.0;
	for (size_t n = L - 1; n < y.size(); n++) {
		double v = 0.0;
		for (int k = 0; k < L; k++)
			v += h[k] * y[n - k];
		high += v * v;
		all += y[n] * y[n];
	}
	const double db = 10.0 * std::log10(std::max(high, 1e-30) / std::max(all, 1e-30));
	std::printf("FREIN          images %.1f dB under the tone\n", -db);
	if (!(all > 1.0) || db > -60.0)
		FAIL("FREIN: a break from 0.97x to 0.9x lets the images through %.1f dB under the tone, want 60", -db);
	drop(m);
}

// A cOPIA patch saved before Drive got eight curves and Filter ten types keeps its choices: each is stored as
// its place in the list (0..1), so the value is rewritten when the list grows.
static void copiaOldPatch(plugin::Model *model) {
	step("COPIA", "patch saved with the shorter choice lists");
	engine::Module *m = fresh(model);
	json_t *j = m->toJson();
	json_t *data = json_object_get(j, "data");
	json_object_del(data, "choiceLists");
	json_t *slots = json_object_get(json_array_get(json_object_get(data, "scenes"), 0), "slots");
	// slot 0: Drive (fx 8), curve "Shift" (3 of 0..3); slot 1: Filter (fx 11), type "High pass" (1 of 0..4)
	// slots 2 and 3: values between two choices (Rand, Mutate), which MORPH blends before taking the
	// choice: the rescale has to be linear
	const int fx[4] = {8, 11, 8, 11};
	const double old[4] = {1.0, 0.25, 0.2, 0.6}, want[4] = {3.0 / 7.0, 1.0 / 9.0, 0.2 * 3 / 7, 0.6 * 4 / 9};
	for (int s = 0; s < 4; s++) {
		json_t *o = json_array_get(slots, s);
		json_object_set_new(o, "fx", json_integer(fx[s]));
		json_array_set_new(json_object_get(o, "p"), 0, json_real(old[s]));
	}
	engine::Module *b = fresh(model);
	b->fromJson(j);
	json_t *after = dataOf(b);
	json_t *out = json_object_get(json_array_get(json_object_get(after, "scenes"), 0), "slots");
	for (int s = 0; s < 4; s++) {
		const double got = json_number_value(json_array_get(json_object_get(json_array_get(out, s), "p"), 0));
		if (std::fabs(got - want[s]) > 1e-6)
			FAIL("COPIA: old choice of slot %d: %g, expected %g", s + 1, got, want[s]);
	}
	json_decref(after);
	json_decref(j);
	drop(m);
	drop(b);
}

static double copiaP(json_t *data, int slot, int k) {
	json_t *slots = json_object_get(json_array_get(json_object_get(data, "scenes"), 0), "slots");
	return json_number_value(json_array_get(json_object_get(json_array_get(slots, slot), "p"), k));
}

static void copiaRun(engine::Module *m, int frames) {
	engine::Module::ProcessArgs args;
	args.sampleRate = 48000.f;
	args.sampleTime = 1.f / 48000.f;
	for (int i = 0; i < frames; i++) {
		args.frame = i;
		m->process(args);
	}
}

// The Gate's drawn steps and Level threshold edited in cOPIA's slot menu come back from the patch; a patch
// without them (saved before, or never edited) gives bidoo-dsp's defaults, and saves none.
static json_t *copiaGate(json_t *data, int scene, int slot) {
	json_t *slots = json_object_get(json_array_get(json_object_get(data, "scenes"), scene), "slots");
	return json_object_get(json_array_get(slots, slot), "gate");
}

static void copiaGateSettings(plugin::Model *model) {
	step("COPIA", "the Gate's drawn steps and threshold in the patch");
	engine::Module *m = fresh(model);
	json_t *j = m->toJson();
	json_t *data = json_object_get(j, "data");
	for (int sc = 0; sc < 8; sc++)
		for (int s = 0; s < 8; s++)
			if (copiaGate(data, sc, s))
				FAIL("COPIA: a new module saves Gate settings (scene %d, slot %d)", sc + 1, s + 1);
	// scene 1 slot 4 (the Gate of a new module) and scene 3 slot 1
	const int where[2][2] = {{0, 3}, {2, 0}};
	float steps[2][16], thr[2] = {0.01f, 0.5f};
	for (int w = 0; w < 2; w++) {
		json_t *gj = json_object(), *st = json_array();
		for (int i = 0; i < 16; i++) {
			steps[w][i] = (float)((i * 7 + w * 3) % 16) / 15.f;
			json_array_append_new(st, json_real(steps[w][i]));
		}
		json_object_set_new(gj, "steps", st);
		json_object_set_new(gj, "threshold", json_real(thr[w]));
		json_t *slots = json_object_get(json_array_get(json_object_get(data, "scenes"), where[w][0]), "slots");
		json_object_set_new(json_array_get(slots, where[w][1]), "gate", gj);
	}
	engine::Module *b = fresh(model);
	b->fromJson(j);
	json_t *after = dataOf(b);
	for (int w = 0; w < 2; w++) {
		json_t *gj = copiaGate(after, where[w][0], where[w][1]);
		if (!gj) {
			FAIL("COPIA: scene %d slot %d lost its Gate settings", where[w][0] + 1, where[w][1] + 1);
			continue;
		}
		json_t *st = json_object_get(gj, "steps");
		for (int i = 0; i < 16; i++)
			if ((float)json_number_value(json_array_get(st, i)) != steps[w][i])
				FAIL("COPIA: scene %d slot %d, Gate step %d: %g, expected %g", where[w][0] + 1, where[w][1] + 1, i + 1,
				     json_number_value(json_array_get(st, i)), steps[w][i]);
		if ((float)json_number_value(json_object_get(gj, "threshold")) != thr[w])
			FAIL("COPIA: scene %d slot %d, Gate threshold: %g, expected %g", where[w][0] + 1, where[w][1] + 1,
			     json_number_value(json_object_get(gj, "threshold")), thr[w]);
	}
	// a patch without them over the edited module: the defaults again
	json_t *plain = m->toJson();
	b->fromJson(plain);
	json_t *again = dataOf(b);
	for (int w = 0; w < 2; w++)
		if (copiaGate(again, where[w][0], where[w][1]))
			FAIL("COPIA: a patch without Gate settings kept the edited ones (scene %d, slot %d)", where[w][0] + 1,
			     where[w][1] + 1);
	json_decref(again);
	json_decref(plain);
	json_decref(after);
	json_decref(j);
	drop(m);
	drop(b);
}

// Initialize (Rack's onReset) gives every slot of every scene the freq, filter, live and weight of a new module,
// and the rest of what a new module has: its scenes (scene 1's pattern drawn as the constructor does, the others
// empty, every seed and knob) and its mutes.
static json_t *copiaSlot(json_t *data, int scene, int slot) {
	json_t *slots = json_object_get(json_array_get(json_object_get(data, "scenes"), scene), "slots");
	return json_array_get(slots, slot);
}

static double copiaVal(json_t *v) {
	if (!v)
		return NAN;
	return json_is_boolean(v) ? (json_is_true(v) ? 1.0 : 0.0) : json_number_value(v);
}

static void copiaReset(plugin::Model *model) {
	step("COPIA", "Initialize gives what a new module has: slots, scenes, mutes");
	engine::Module *m = fresh(model);
	json_t *base = dataOf(m);
	json_t *j = m->toJson();
	json_t *data = json_object_get(j, "data");
	for (int sc = 0; sc < 8; sc++)
		for (int s = 0; s < 8; s++) {
			json_t *o = copiaSlot(data, sc, s);
			json_object_set_new(o, "freq", json_real(0.1 + 0.05 * s));
			json_object_set_new(o, "filter", json_integer(1 + (sc + s) % 4));
			json_object_set_new(o, "live", json_true());
			json_object_set_new(o, "weight", json_real(0.25));
			json_t *ps = json_object_get(o, "p");
			for (size_t k = 0; k < json_array_size(ps); k++)
				json_array_set_new(ps, k, json_real(0.3));
		}
	json_t *mutes = json_object_get(data, "mute");
	for (size_t s = 0; s < json_array_size(mutes); s++)
		json_array_set_new(mutes, s, json_true());
	json_object_set_new(data, "morphB", json_integer(3));
	for (int sc = 0; sc < 8; sc++) {
		json_t *sj = json_array_get(json_object_get(data, "scenes"), sc);
		json_object_set_new(sj, "used", json_true());
		json_object_set_new(sj, "seed", json_integer(777 + sc));
		json_object_set_new(sj, "grid", json_integer(0));
		json_object_set_new(sj, "bars", json_integer(2));
		json_t *lanes = json_object_get(sj, "lanes"), *blocks = json_array();
		for (size_t l = 0; l < json_array_size(lanes); l++) {
			json_array_set_new(lanes, l, json_string("#---.#-.#"));
			for (int s : {0, 5, 7}) {
				json_t *bj = json_array();
				for (int v : {(int)l, s, 50, 1, 60, 2})
					json_array_append_new(bj, json_integer(v));
				json_array_append_new(blocks, bj);
			}
		}
		json_object_set_new(sj, "blocks", blocks);
	}
	engine::Module *b = fresh(model);
	b->fromJson(j);
	json_t *edited = dataOf(b);
	if (copiaVal(json_object_get(copiaSlot(edited, 2, 5), "freq")) != (double)(float)(0.1 + 0.05 * 5))
		FAIL("COPIA: the edited freq did not load (scene 3, slot 6)");
	APP->engine->resetModule(b);
	json_t *after = dataOf(b);
	const char *keys[4] = {"freq", "filter", "live", "weight"};
	for (const char *k : keys) {
		int wrong = 0, sc0 = 0, s0 = 0;
		for (int sc = 0; sc < 8; sc++)
			for (int s = 0; s < 8; s++)
				if (copiaVal(json_object_get(copiaSlot(after, sc, s), k)) != copiaVal(json_object_get(copiaSlot(base, sc, s), k)))
					if (wrong++ == 0)
						sc0 = sc, s0 = s;
		if (wrong)
			FAIL("COPIA: after Initialize, %s differs from a new module's in %d slots (first: scene %d slot %d, %g, expected %g)",
			     k, wrong, sc0 + 1, s0 + 1, copiaVal(json_object_get(copiaSlot(after, sc0, s0), k)),
			     copiaVal(json_object_get(copiaSlot(base, sc0, s0), k)));
	}
	for (int sc = 0; sc < 8; sc++) {
		json_t *got = json_array_get(json_object_get(after, "scenes"), sc), *want = json_array_get(json_object_get(base, "scenes"), sc);
		std::string keys;
		const char *k;
		json_t *v;
		json_object_foreach(want, k, v)
			if (!json_equal(v, json_object_get(got, k)))
				keys += std::string(keys.empty() ? "" : ", ") + k;
		json_object_foreach(got, k, v)
			if (!json_object_get(want, k))
				keys += std::string(keys.empty() ? "" : ", ") + k;
		if (!keys.empty())
			FAIL("COPIA: after Initialize, scene %d differs from a new module's in: %s", sc + 1, keys.c_str());
	}
	for (const char *k : {"mute", "morphB"})
		if (!json_equal(json_object_get(after, k), json_object_get(base, k)))
			FAIL("COPIA: after Initialize, %s differs from a new module's", k);
	json_decref(after);
	json_decref(edited);
	json_decref(j);
	json_decref(base);
	drop(m);
	drop(b);
}

// A cOPIA patch saved when Delay had three modes ("choiceLists" 2) keeps its mode, and its Delay and Gate play
// as then (Delay synced, Gate on its pattern: their fifth knob was not there). RAND and MUTATE leave those two
// knobs alone (Rand draws the same knobs as before they came).
static void copiaDelayMode(plugin::Model *model) {
	step("COPIA", "patch saved with three Delay modes");
	engine::Module *m = fresh(model);
	json_t *j = m->toJson();
	json_t *data = json_object_get(j, "data");
	json_object_set_new(data, "choiceLists", json_integer(2));
	json_object_set_new(data, "mutateAmount", json_real(1.0));
	json_t *slots = json_object_get(json_array_get(json_object_get(data, "scenes"), 0), "slots");
	// slots 0..2: Delay (fx 10), mode Tape (2 of 0..2), Ping-pong (1), between two modes (MORPH, the rescale
	// is linear); slot 3: Gate (fx 4)
	const int fx[4] = {10, 10, 10, 4};
	const double mode[3] = {1.0, 0.5, 0.3}, want[3] = {0.4, 0.2, 0.12};
	for (int s = 0; s < 4; s++) {
		json_t *o = json_array_get(slots, s);
		json_object_set_new(o, "fx", json_integer(fx[s]));
		if (s < 3)
			json_array_set_new(json_object_get(o, "p"), 2, json_real(mode[s]));
		json_array_set_new(json_object_get(o, "p"), 4, json_real(0.7));
	}
	engine::Module *b = fresh(model);
	b->fromJson(j);
	json_t *after = dataOf(b);
	for (int s = 0; s < 4; s++) {
		if (s < 3 && std::fabs(copiaP(after, s, 2) - want[s]) > 1e-6)
			FAIL("COPIA: old Delay mode of slot %d: %g, expected %g", s + 1, copiaP(after, s, 2), want[s]);
		if (copiaP(after, s, 4) != 0.0)
			FAIL("COPIA: old patch, fifth knob of slot %d: %g, expected 0 (%s)", s + 1, copiaP(after, s, 4),
			     s < 3 ? "Sync" : "Pattern");
	}
	// saved again and loaded: today's scale, not rescaled a second time
	step("COPIA", "patch saved with six Delay modes");
	engine::Module *c = fresh(model);
	json_t *again = c->toJson();
	json_object_set_new(again, "data", json_deep_copy(after));
	c->fromJson(again);
	json_t *twice = dataOf(c);
	for (int s = 0; s < 3; s++)
		if (copiaP(twice, s, 2) != copiaP(after, s, 2))
			FAIL("COPIA: Delay mode of slot %d moved on the second load: %g, then %g", s + 1, copiaP(after, s, 2),
			     copiaP(twice, s, 2));
	// RAND, then MUTATE (amount 1): the other knobs move, Delay's Free time and Gate's Mode stay
	const int RAND = 3, MUTATE = 4;
	copiaRun(c, 256);   // the buttons' triggers start high: released first
	for (int press : {RAND, MUTATE}) {
		step("COPIA", press == RAND ? "RAND" : "MUTATE");
		json_t *before = dataOf(c);
		c->params[press].setValue(1.f);
		copiaRun(c, 256);
		c->params[press].setValue(0.f);
		copiaRun(c, 256);
		json_t *now = dataOf(c);
		bool moved = false;
		for (int s = 0; s < 4; s++) {
			moved = moved || copiaP(now, s, 1) != copiaP(before, s, 1);
			if (copiaP(now, s, 4) != 0.0)
				FAIL("COPIA: %s drew the fifth knob of slot %d: %g", press == RAND ? "RAND" : "MUTATE", s + 1,
				     copiaP(now, s, 4));
		}
		if (!moved)
			FAIL("COPIA: %s moved no knob", press == RAND ? "RAND" : "MUTATE");
		json_decref(now);
		json_decref(before);
	}
	json_decref(twice);
	json_decref(again);
	json_decref(after);
	json_decref(j);
	drop(m);
	drop(b);
	drop(c);
}

int main(int argc, char **argv) {
	if (argc < 2) {
		std::printf("usage: module_harness <user folder> [model slug ...]\n");
		return 2;
	}
	// HARNESS_SEED=n changes the knobs and signals tried (the same seed gives the same run)
	if (const char *seed = std::getenv("HARNESS_SEED"))
		rng.seed(std::strtoul(seed, NULL, 10));
	settings::headless = true;
	system::init();   // the clock stepBlock reads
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
	std::set<std::string> only;
	for (int i = 2; i < argc; i++)
		only.insert(argv[i]);
	int models = 0;
	for (plugin::Model *model : bidoo->models) {
		if (!only.empty() && !only.count(model->slug))
			continue;
		models++;
		const char *slug = model->slug.c_str();
		step(slug, "run");
		engine::Module *m = fresh(model);
		run(m, slug, 1500, true);   // 1 s at 48 kHz, the knobs moved every 64 blocks
		// the engine's rate changed while it runs (onSampleRateChange), then back
		for (float rate : {96000.f, 44100.f, 48000.f}) {
			step(slug, rate == 96000.f ? "run at 96 kHz" : rate == 44100.f ? "run at 44.1 kHz" : "run at 48 kHz again");
			APP->engine->setSampleRate(rate);
			run(m, slug, 400, true);
		}
		drop(m);
		roundTrip(model);
		if (model->slug == "COPIA")
			copiaOldPatch(model);
		if (model->slug == "COPIA")
			copiaDelayMode(model);
		if (model->slug == "COPIA")
			copiaGateSettings(model);
		if (model->slug == "COPIA")
			copiaReset(model);
		if (model->slug == "FREIN") {
			freinTape(model);
			freinTapeNan(model);
			freinImages(model);
		}
		damaged(model);
	}
	std::printf("%d modules, %d failures\n", models, failures);
	std::fflush(stdout);
	// left to the OS: the modules' worker threads and Rack's globals
	std::_Exit(failures ? 1 : 0);
}
