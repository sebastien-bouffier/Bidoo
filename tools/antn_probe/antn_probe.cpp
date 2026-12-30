// antN probe: one stream in one antN module of Rack's own engine, without a window, paced in real time. It prints
// one line: OK and the seconds of sound heard, or FAIL and why (no sound, or still buffering). The reason and the
// format antN found are in the log this run writes (argv[2]); antn_probe.py reads it. Not part of the plugin build.
//
// Build (C:/msys64/mingw64/bin on PATH), from the plugin folder:
//   g++ -std=c++17 -O1 -D_USE_MATH_DEFINES -I G:/Rack-SDK/include -I G:/Rack-SDK/dep/include tools/antn_probe/antn_probe.cpp
//       -L G:/Rack-SDK -lRack -o <dir>/antn_probe.exe
// Run: python tools/antn_probe/antn_probe.py, or by hand, with Rack Pro's libRack.dll on PATH:
//   antn_probe.exe <user folder holding plugins-win-x64/Bidoo/> <log file> <url> [seconds, default 10]
// Like module_harness.cpp, it starts Rack itself, so it includes Rack's headers one by one (PRIVATE is empty there).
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
#include <patch.hpp>
#include <history.hpp>
#include <jansson.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace rack;

static void finish(const char *line) {
	std::printf("%s\n", line);
	std::fflush(stdout);
	logger::destroy();
	// the module's worker may be inside a transfer: the process ends without joining it
	std::_Exit(0);
}

int main(int argc, char **argv) {
	if (argc < 4) {
		std::printf("usage: antn_probe <user folder> <log file> <url> [seconds]\n");
		return 2;
	}
	const double seconds = argc > 4 ? std::atof(argv[4]) : 10.0;

	settings::headless = true;
	system::init();
	asset::systemDir = "C:/Program Files/VCV/Rack2Pro";
	asset::userDir = argv[1];
	logger::logPath = argv[2];
	logger::init();
	random::init();
	settings::init();
	plugin::init();
	contextSet(new Context);
	APP->engine = new engine::Engine;
	APP->history = new history::State;
	APP->patch = new patch::Manager;
	const float sampleRate = 48000.f;
	APP->engine->setSampleRate(sampleRate);

	plugin::Plugin *p = plugin::getPlugin("Bidoo");
	plugin::Model *model = p ? p->getModel("antN") : nullptr;
	if (!model)
		finish("FAIL no antN module in the user folder");
	engine::Module *m = model->createModule();
	APP->engine->addModule(m);
	for (engine::Output &out : m->outputs)
		out.channels = 1;

	json_t *data = json_object();
	json_object_set_new(data, "url", json_string(argv[3]));
	m->dataFromJson(data);
	json_decref(data);

	engine::Module::ProcessArgs args;
	args.sampleRate = sampleRate;
	args.sampleTime = 1.f / sampleRate;
	args.frame = 0;

	// 10 ms of frames per 10 ms of wall clock, so a live stream comes as fast as it plays
	const int block = 480;
	const auto tick = std::chrono::milliseconds(10);
	auto next = std::chrono::steady_clock::now();
	const int64_t limit = (int64_t)(seconds * sampleRate);
	int64_t heard = 0;   // samples of either side above the silence floor
	const int64_t enough = (int64_t)sampleRate;   // one second of sound is a playing stream
	for (int64_t f = 0; f < limit; f += block) {
		for (int i = 0; i < block; i++, args.frame++) {
			// the button, pressed on the second frame (a Schmitt trigger starts high: a press on the first is not one)
			m->params[1].setValue(args.frame == 1 ? 1.f : 0.f);
			m->process(args);
			float l = m->outputs[0].getVoltage(), r = m->outputs[1].getVoltage();
			if (!std::isfinite(l) || !std::isfinite(r) || std::fabs(l) > 50.f || std::fabs(r) > 50.f)
				finish("FAIL output not finite or over 50 V");
			if (std::fabs(l) > 1e-4f || std::fabs(r) > 1e-4f)
				heard++;
		}
		if (heard >= enough)
			break;
		next += tick;
		std::this_thread::sleep_until(next);
	}
	char line[128];
	if (heard >= sampleRate / 4)
		std::snprintf(line, sizeof line, "OK %.2f s of sound", heard / (double)sampleRate);
	else if (heard > 0)
		std::snprintf(line, sizeof line, "FAIL only %.2f s of sound", heard / (double)sampleRate);
	else
		std::snprintf(line, sizeof line, "FAIL no sound in %.0f s", seconds);
	finish(line);
}
