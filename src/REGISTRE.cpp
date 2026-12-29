// rEgIStRE: an indexed four-track sequencer. Each step holds two indices into its track's voltage tables, a duration and
// a gate in clock pulses; patterns divide the tracks; parts hold loops and reset steps and switch at the end of a loop;
// groups of steps take transforms and CVs from the X, Y and Z bus; recording writes steps from CV and gate inputs.
// The sequencer is src/RegistreEngine.hpp; this file is the module and its undo, its screen is RegistreScreen.hpp (with its
// keyboard, mouse and drawing parts).
#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "RegistreEngine.hpp"
#include "PatternSync.hpp"
#include <osdialog.h>
#include <mutex>

using namespace registre;

struct REGISTRE : BidooModule {
	enum ParamIds {
		RUN_PARAM,
		GO_PARAM,
		HOLD_PARAM,
		COMMIT_PARAM,
		PUNCH_PARAM,
		NUM_PARAMS
	};
	enum InputIds {
		CLOCK_INPUT,
		RESET_INPUT,
		RUN_INPUT,
		TRANSPOSE_INPUT,
		PART_INPUT,
		GO_INPUT,
		ENUMS(MOD_CV_INPUTS, kChannels),
		ENUMS(MOD_GATE_INPUTS, kChannels),
		REC_A_INPUT,
		REC_B_INPUT,
		REC_GATE_INPUT,
		REC_DUR_INPUT,
		REC_INSERT_INPUT,
		REC_DELETE_INPUT,
		PUNCH_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		ENUMS(A_OUTPUTS, kTracks),
		ENUMS(B_OUTPUTS, kTracks),
		ENUMS(GATE_OUTPUTS, kTracks),
		POLY_A_OUTPUT,
		POLY_B_OUTPUT,
		POLY_GATE_OUTPUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		NUM_LIGHTS
	};

	registre::Engine engine;
	dsp::SchmittTrigger clockTrigger, resetTrigger, runTrigger, goTrigger, insertTrigger, deleteTrigger;
	// clock, reset and run, kPatternLead samples late while PART or GO is patched (PatternSync.hpp)
	PatternLateInput lateClock, lateReset, lateRun;
	dsp::SchmittTrigger modGate[kChannels], punchGate;

	// The document: what the screen shows and edits, on the UI thread. The audio plays copies of it (Engine::handoff).
	// The lock is only between the UI and the patch's saving and loading: process() never takes it
	std::recursive_mutex docMutex;
	std::unique_ptr<Song> doc{new Song};
	std::unique_ptr<Song> committed{new Song};        // what was last handed to the audio (HOLD discards back to it)
	std::vector<uint8_t> snapshots[16];
	std::string snapshotNames[16];
	std::mt19937 rng{std::random_device{}()};
	std::atomic<int> uiPart{1};                        // the part whose loops and reset steps the screen edits
	int commitAt = COMMIT_PATTERN;                     // a commit in HOLD waits for the end of a step, pattern or loop
	int commitTrack = 0;
	bool hold = false;
	int midiPulsesPerBeat = 4, midiBeatsPerBar = 4;

	// Recording, on the UI thread: where real-time takes go, the step that step recording follows, the edit cursor
	uint32_t editUid[kTracks] = {};                    // the screen's cursor on each track
	bool cursorMoved[kTracks] = {};                    // recording moved it: the screen follows
	int takePattern[kTracks] = {}, takePos[kTracks] = {};
	uint32_t stepRecUid[kTracks] = {};
	int recKey = 0;
	double alterTime = -10.0;

	REGISTRE() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		configSwitch(RUN_PARAM, 0.f, 1.f, 1.f, "Run", {"Stopped", "Running"});
		configButton(GO_PARAM, "Go: cue the part shown on the screen (it starts at the end of a loop, as Transition says)");
		configSwitch(HOLD_PARAM, 0.f, 1.f, 0.f, "Hold: edits wait for COMMIT", {"Off: edits play at once", "On: edits wait for COMMIT"});
		configButton(COMMIT_PARAM, "Commit the held edits (at the end of a step, pattern or loop: see the menu; twice: now)");
		configSwitch(PUNCH_PARAM, 0.f, 1.f, 0.f, "Record: punch in the armed tracks", {"Punched out", "Punched in"});
		configInput(CLOCK_INPUT, "Clock: each pulse is a pulse of every track (before its divider and multiplier)");
		configInput(RESET_INPUT, "Reset: each track goes to its reset step (the part's, or the first), at once or at the end of a step, pattern or loop (menu)");
		configInput(RUN_INPUT, "Run: a trigger starts or stops");
		configInput(TRANSPOSE_INPUT, "Transpose CV A: 1/12 V moves the index by one (polyphonic: channel n for track n)");
		configInput(PART_INPUT, "Part: 0.1 V per part, 0 V stops (0 to 9.9 V for parts 0 to 99)");
		configInput(GO_INPUT, "Go: a gate cues the part PART selects (while it stays high, the cue follows PART)");
		static const char *xyz[3] = {"X", "Y", "Z"};
		for (int c = 0; c < kChannels; c++) {
			configInput(MOD_CV_INPUTS + c, rack::string::f("%s CV: added to the steps of the groups that use it (their slopes)", xyz[c]));
			configInput(MOD_GATE_INPUTS + c, rack::string::f("%s gate: high (above 1.5 V) switches the groups to their %s HIGH transforms", xyz[c], xyz[c]));
		}
		configInput(REC_A_INPUT, "Record CV A: quantized to the track's table A");
		configInput(REC_B_INPUT, "Record CV B: quantized to the track's table B");
		configInput(REC_GATE_INPUT, "Record gate (real-time: the notes; step and alter: GATE, 20 per volt, 99 from 5 V)");
		configInput(REC_DUR_INPUT, "Record duration (step and alter: DUR, 20 per volt, 99 from 5 V)");
		configInput(REC_INSERT_INPUT, "Step recording: insert a step after the cursor (it follows the inputs while held)");
		configInput(REC_DELETE_INPUT, "Step recording: delete the step at the cursor");
		configInput(PUNCH_INPUT, "Punch: punched in while high (with the REC button)");
		for (int t = 0; t < kTracks; t++) {
			configOutput(A_OUTPUTS + t, rack::string::f("Track %d CV A", t + 1));
			configOutput(B_OUTPUTS + t, rack::string::f("Track %d CV B", t + 1));
			configOutput(GATE_OUTPUTS + t, rack::string::f("Track %d gate", t + 1));
		}
		configOutput(POLY_A_OUTPUT, "CV A of the four tracks (channel n = track n)");
		configOutput(POLY_B_OUTPUT, "CV B of the four tracks");
		configOutput(POLY_GATE_OUTPUT, "Gates of the four tracks");
		engine.sampleRate = APP->engine->getSampleRate();
		*committed = *doc;
		publish(COMMIT_NOW);
	}

	void onSampleRateChange(const SampleRateChangeEvent &e) override {
		engine.sampleRate = e.sampleRate;
	}

	// UI: hands the document to the audio
	void publish(int at) {
		doc->layout();
		engine.handoff.writeBuffer() = *doc;
		*committed = *doc;
		engine.handoff.publish(at, commitTrack);
	}

	void onReset(const ResetEvent &e) override {
		BidooModule::onReset(e);
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		doc->init();
		for (int i = 0; i < 16; i++) {
			snapshots[i].clear();
			snapshotNames[i].clear();
		}
		uiPart = 1;
		hold = false;
		params[HOLD_PARAM].setValue(0.f);
		for (int t = 0; t < kTracks; t++)
			engine.armed[t] = false;
		publish(COMMIT_NOW);
		engine.resetRequest = true;
	}

	void process(const ProcessArgs &args) override {
		registre::Engine::Io io;
		// A part cue sent on a clock reaches PART and GO a sample after that clock: with either patched the clock, reset
		// and run are heard kPatternLead samples late, so a cue sent on the clock ending a loop is taken at that loop's
		// end, not the next one's (PatternSync.hpp).
		const bool late = inputs[PART_INPUT].isConnected() || inputs[GO_INPUT].isConnected();
		io.clock = clockTrigger.process(lateClock.process(inputs[CLOCK_INPUT], late), 0.1f, 1.f);
		io.reset = resetTrigger.process(lateReset.process(inputs[RESET_INPUT], late), 0.1f, 1.f);
		if (runTrigger.process(lateRun.process(inputs[RUN_INPUT], late), 0.1f, 1.f))
			params[RUN_PARAM].setValue(params[RUN_PARAM].getValue() > 0.5f ? 0.f : 1.f);
		engine.running = params[RUN_PARAM].getValue() > 0.5f;
		io.partGo = goTrigger.process(inputs[GO_INPUT].getVoltage(), 0.1f, 1.f);
		io.partGoHigh = goTrigger.isHigh();
		if (inputs[PART_INPUT].isConnected())
			io.partCv = clamp((int)std::floor(inputs[PART_INPUT].getVoltage() * 10.f + 1e-3f), 0, kParts - 1);
		else if (io.partGo)
			io.partCv = uiPart.load();
		const int tc = inputs[TRANSPOSE_INPUT].getChannels();
		for (int t = 0; t < kTracks; t++)
			io.transpose[t] = tc == 0 ? 0.f : inputs[TRANSPOSE_INPUT].getVoltage(tc == 1 ? 0 : std::min(t, tc - 1));
		for (int c = 0; c < kChannels; c++) {
			io.modCv[c] = inputs[MOD_CV_INPUTS + c].getVoltage();
			modGate[c].process(inputs[MOD_GATE_INPUTS + c].getVoltage(), 0.5f, 1.5f);
			io.modHigh[c] = modGate[c].isHigh();
		}
		io.recAOn = inputs[REC_A_INPUT].isConnected();
		io.recBOn = inputs[REC_B_INPUT].isConnected();
		io.recGateOn = inputs[REC_GATE_INPUT].isConnected();
		io.recDurOn = inputs[REC_DUR_INPUT].isConnected();
		io.recA = inputs[REC_A_INPUT].getVoltage();
		io.recB = inputs[REC_B_INPUT].getVoltage();
		io.recGateV = inputs[REC_GATE_INPUT].getVoltage();
		io.recDurV = inputs[REC_DUR_INPUT].getVoltage();
		io.recInsert = insertTrigger.process(inputs[REC_INSERT_INPUT].getVoltage(), 0.5f, 1.5f);
		io.recDelete = deleteTrigger.process(inputs[REC_DELETE_INPUT].getVoltage(), 0.5f, 1.5f);
		punchGate.process(inputs[PUNCH_INPUT].getVoltage(), 0.5f, 1.5f);
		io.punch = params[PUNCH_PARAM].getValue() > 0.5f || punchGate.isHigh();
		engine.process(io);
		for (int t = 0; t < kTracks; t++) {
			outputs[A_OUTPUTS + t].setVoltage(io.a[t]);
			outputs[B_OUTPUTS + t].setVoltage(io.b[t]);
			outputs[GATE_OUTPUTS + t].setVoltage(io.gate[t]);
			outputs[POLY_A_OUTPUT].setVoltage(io.a[t], t);
			outputs[POLY_B_OUTPUT].setVoltage(io.b[t], t);
			outputs[POLY_GATE_OUTPUT].setVoltage(io.gate[t], t);
		}
		outputs[POLY_A_OUTPUT].setChannels(kTracks);
		outputs[POLY_B_OUTPUT].setChannels(kTracks);
		outputs[POLY_GATE_OUTPUT].setChannels(kTracks);
	}

	// ---- Undo: the song before and after each edit, in the compact form with the steps' uids (a few kB)
	struct EditAction : history::ModuleAction {
		std::vector<uint8_t> before, after;
		int mergeKey = 0;
		void apply(const std::vector<uint8_t> &blob) {
			REGISTRE *m = dynamic_cast<REGISTRE *>(APP->engine->getModule(moduleId));
			if (m)
				m->restore(blob);
		}
		void undo() override { apply(before); }
		void redo() override { apply(after); }
	};

	void restore(const std::vector<uint8_t> &blob) {
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		if (deserialize(blob.data(), blob.size(), *doc) && !hold)
			publish(COMMIT_NOW);
	}

	// Runs an edit of the document and adds it to Rack's undo history if it changed anything. Edits with the same
	// mergeKey in a row (a drag, the wheel on one cell, a recorded take) are one action. UI thread.
	template <typename F>
	void edit(const char *name, int mergeKey, F change) {
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		std::vector<uint8_t> before, after;
		serialize(*doc, before, true);
		Editor ed{*doc, rng};
		change(ed);
		doc->layout();
		serialize(*doc, after, true);
		if (before == after)
			return;
		if (!hold)
			publish(COMMIT_NOW);
		history::State *h = APP->history;
		if (!h)
			return;
		if (mergeKey && h->actionIndex > 0 && h->actionIndex <= (int)h->actions.size()) {
			EditAction *last = dynamic_cast<EditAction *>(h->actions[h->actionIndex - 1]);
			if (last && last->moduleId == id && last->mergeKey == mergeKey && h->actionIndex == (int)h->actions.size()) {
				last->after = after;
				return;
			}
		}
		EditAction *a = new EditAction;
		a->name = rack::string::f("rEgIStRE %s", name);
		a->moduleId = id;
		a->before = std::move(before);
		a->after = std::move(after);
		a->mergeKey = mergeKey;
		h->push(a);
	}

	// ---- HOLD and COMMIT, from the panel's buttons (UI thread)
	void setHold(bool on) {
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		if (on == hold)
			return;
		hold = on;
		if (!on) {
			// leaving HOLD without committing drops the held edits, as an undoable edit
			std::unique_ptr<Song> kept(new Song(*committed));
			edit("drop held edits", 0, [&](Editor &ed) { ed.s = *kept; });
			publish(COMMIT_NOW);
		}
	}

	void commit() {
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		// pressed again while one waits: now
		publish(engine.shownCommitPending.load() ? COMMIT_NOW : commitAt);
	}

	// ---- Snapshots: the whole song, in the patch
	void saveSnapshot(int i) {
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		serialize(*doc, snapshots[i]);
	}

	bool loadSnapshot(int i) {
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		if (snapshots[i].empty())
			return false;
		const std::vector<uint8_t> blob = snapshots[i];
		edit("load snapshot", 0, [&](Editor &ed) { deserialize(blob.data(), blob.size(), ed.s); });
		if (!hold)
			engine.resetRequest = true;       // as the hardware: every cursor back to its start
		return true;
	}

	bool importMidiFile(const std::string &path) {
		std::vector<uint8_t> data = system::readFile(path);
		if (data.empty())
			return false;
		bool ok = false;
		edit("import MIDI file", 0, [&](Editor &ed) { ok = importMidi(data.data(), data.size(), ed.s, midiPulsesPerBeat, midiBeatsPerBar); });
		if (ok && !hold)
			engine.resetRequest = true;
		return ok;
	}

	// ---- What the audio recorded, into the document (UI thread, once a frame)
	void insertRecorded(int t, const Step *steps, int n, int key) {
		edit("record", key, [&](Editor &ed) {
			Track &k = ed.s.tracks[t];
			for (int j = 0; j < n; j++) {
				if (takePattern[t] >= k.numPatterns || k.patternLength[takePattern[t]] >= kMaxPatternSteps) {
					// the pattern is full: a new one after it
					const int p = std::min<int>(takePattern[t] + 1, k.numPatterns);
					if (!ed.insertPattern(t, p, nullptr, 0))
						return;
					takePattern[t] = p;
					takePos[t] = 0;
				}
				if (!ed.insertSteps(t, takePattern[t], takePos[t], &steps[j], 1))
					return;
				takePos[t]++;
			}
		});
	}

	void drainRecording() {
		RecEvent e;
		while (engine.recQueue.pop(e)) {
			const int t = e.track;
			Track &k = doc->tracks[t];
			const int cur = k.indexOf(editUid[t]);
			switch (e.type) {
				case EV_TAKE: {
					// where the take goes: a new pattern at the end of the track, or after the cursor's pattern, or after
					// the cursor's step
					recKey = (int)(random::u32() & 0x7fffffff) | 1;
					const int focus = doc->rec.focus;
					if (focus == REC_AT_STEP && cur >= 0) {
						takePattern[t] = k.stepPattern[cur];
						takePos[t] = cur - k.patternStart[takePattern[t]] + 1;
					}
					else {
						const int p = (focus == REC_PATTERN && cur >= 0) ? k.stepPattern[cur] + 1 : k.numPatterns;
						edit("record", recKey, [&](Editor &ed) { ed.insertPattern(t, p, nullptr, 0); });
						takePattern[t] = p;
						takePos[t] = 0;
					}
					break;
				}
				case EV_NOTE: {
					Step proto;
					proto.v[CV_A] = e.a;
					proto.v[CV_B] = e.b;
					Step steps[16];
					const int n = noteSteps(e.dur, e.gate, proto, steps, 16);
					insertRecorded(t, steps, n, recKey);
					break;
				}
				case EV_INSERT: {
					// step recording: a step after the cursor, with the inputs' values; it follows them while INSERT is held
					Step s = cur >= 0 ? k.steps[cur] : Step();
					s.groups = 0;
					stepValues(t, s);
					int p = 0, pos = 0;
					if (cur >= 0) {
						p = k.stepPattern[cur];
						pos = cur - k.patternStart[p] + 1;
					}
					else if (k.numPatterns == 0)
						edit("step record", 0, [&](Editor &ed) { ed.insertPattern(t, 0, nullptr, 0); });
					uint32_t uid = 0;
					edit("step record", 0, [&](Editor &ed) {
						if (ed.insertSteps(t, p, pos, &s, 1))
							uid = ed.s.tracks[t].steps[ed.s.tracks[t].patternStart[p] + pos].uid;
					});
					if (uid) {
						stepRecUid[t] = uid;
						editUid[t] = uid;
						cursorMoved[t] = true;
					}
					break;
				}
				case EV_DELETE:
					if (cur >= 0) {
						const uint32_t prev = cur > 0 ? k.steps[cur - 1].uid : (k.numSteps > 1 ? k.steps[1].uid : 0);
						edit("step record", 0, [&](Editor &ed) { ed.deleteSteps(t, cur, 1); });
						editUid[t] = prev;
						cursorMoved[t] = true;
					}
					break;
				case EV_ALTER: {
					// one undo action per run of altering
					const double now = system::getTime();
					if (now - alterTime > 1.0)
						recKey = (int)(random::u32() & 0x7fffffff) | 1;
					alterTime = now;
					const uint32_t uid = e.uid;
					edit("alter", recKey, [&](Editor &ed) {
						Track &kk = ed.s.tracks[t];
						const int i = kk.indexOf(uid);
						if (i < 0)
							return;
						const int vals[NUM_FIELDS] = {e.a, e.b, e.dur, e.gate};
						for (int f = 0; f < NUM_FIELDS; f++)
							if (e.mask & (1 << f))
								kk.steps[i].v[f] = (uint8_t)vals[f];
					});
					break;
				}
			}
		}
		// the step being step-recorded follows the inputs while INSERT is held
		for (int t = 0; t < kTracks; t++) {
			if (!stepRecUid[t])
				continue;
			if (inputs[REC_INSERT_INPUT].getVoltage() < 1.f) {
				stepRecUid[t] = 0;
				continue;
			}
			const uint32_t uid = stepRecUid[t];
			const int i = doc->tracks[t].indexOf(uid);
			if (i < 0)
				continue;
			Step s = doc->tracks[t].steps[i];
			stepValues(t, s);
			if (!(s == doc->tracks[t].steps[i]))
				edit("step record", (int)uid, [&](Editor &ed) { ed.s.tracks[t].steps[i] = s; });
		}
	}

	// The step recording inputs' values on a step, from the connected inputs
	void stepValues(int t, Step &s) {
		const Track &k = doc->tracks[t];
		if (inputs[REC_A_INPUT].isConnected())
			s.v[CV_A] = (uint8_t)nearestIndex(k.table[0], inputs[REC_A_INPUT].getVoltage());
		if (inputs[REC_B_INPUT].isConnected())
			s.v[CV_B] = (uint8_t)nearestIndex(k.table[1], inputs[REC_B_INPUT].getVoltage());
		if (inputs[REC_GATE_INPUT].isConnected())
			s.v[GATE] = (uint8_t)clamp((int)std::floor(inputs[REC_GATE_INPUT].getVoltage() * 20.f), 0, kMaxValue);
		if (inputs[REC_DUR_INPUT].isConnected())
			s.v[DUR] = (uint8_t)clamp((int)std::floor(inputs[REC_DUR_INPUT].getVoltage() * 20.f), 0, kMaxValue);
	}

	json_t *dataToJson() override {
		json_t *rootJ = BidooModule::dataToJson();
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		std::vector<uint8_t> blob;
		serialize(*doc, blob);
		json_object_set_new(rootJ, "song", json_string(rack::string::toBase64(blob.data(), blob.size()).c_str()));
		json_t *snapJ = json_array();
		json_t *namesJ = json_array();
		for (int i = 0; i < 16; i++) {
			json_array_append_new(snapJ, snapshots[i].empty() ? json_null() : json_string(rack::string::toBase64(snapshots[i].data(), snapshots[i].size()).c_str()));
			json_array_append_new(namesJ, json_string(snapshotNames[i].c_str()));
		}
		json_object_set_new(rootJ, "snapshots", snapJ);
		json_object_set_new(rootJ, "snapshotNames", namesJ);
		json_object_set_new(rootJ, "part", json_integer(uiPart.load()));
		json_object_set_new(rootJ, "playingPart", json_integer(engine.shownPart.load()));
		json_object_set_new(rootJ, "commitAt", json_integer(commitAt));
		json_object_set_new(rootJ, "commitTrack", json_integer(commitTrack));
		json_t *armJ = json_array();
		for (int t = 0; t < kTracks; t++)
			json_array_append_new(armJ, json_boolean(engine.armed[t].load()));
		json_object_set_new(rootJ, "armed", armJ);
		json_object_set_new(rootJ, "midiPulsesPerBeat", json_integer(midiPulsesPerBeat));
		json_object_set_new(rootJ, "midiBeatsPerBar", json_integer(midiBeatsPerBar));
		return rootJ;
	}

	void dataFromJson(json_t *rootJ) override {
		BidooModule::dataFromJson(rootJ);
		std::lock_guard<std::recursive_mutex> lock(docMutex);
		json_t *songJ = json_object_get(rootJ, "song");
		if (json_is_string(songJ)) {
			const std::vector<uint8_t> blob = rack::string::fromBase64(json_string_value(songJ));
			deserialize(blob.data(), blob.size(), *doc);
		}
		json_t *snapJ = json_object_get(rootJ, "snapshots"), *namesJ = json_object_get(rootJ, "snapshotNames");
		for (size_t i = 0; i < 16; i++) {
			json_t *s = snapJ ? json_array_get(snapJ, i) : nullptr;
			snapshots[i] = json_is_string(s) ? rack::string::fromBase64(json_string_value(s)) : std::vector<uint8_t>();
			json_t *n = namesJ ? json_array_get(namesJ, i) : nullptr;
			snapshotNames[i] = json_is_string(n) ? json_string_value(n) : "";
		}
		if (json_t *j = json_object_get(rootJ, "part"))
			uiPart = clamp((int)json_integer_value(j), 0, kParts - 1);
		if (json_t *j = json_object_get(rootJ, "playingPart"))
			engine.setPart = clamp((int)json_integer_value(j), 0, kParts - 1);
		if (json_t *j = json_object_get(rootJ, "commitAt"))
			commitAt = clamp((int)json_integer_value(j), 0, (int)COMMIT_LOOP);
		if (json_t *j = json_object_get(rootJ, "commitTrack"))
			commitTrack = clamp((int)json_integer_value(j), 0, kTracks - 1);
		if (json_t *j = json_object_get(rootJ, "armed"))
			for (int t = 0; t < kTracks; t++)
				engine.armed[t] = json_is_true(json_array_get(j, t));
		if (json_t *j = json_object_get(rootJ, "midiPulsesPerBeat"))
			midiPulsesPerBeat = clamp((int)json_integer_value(j), 1, 96);
		if (json_t *j = json_object_get(rootJ, "midiBeatsPerBar"))
			midiBeatsPerBar = clamp((int)json_integer_value(j), 1, 16);
		hold = false;
		params[HOLD_PARAM].setValue(0.f);
		publish(COMMIT_NOW);
		engine.resetRequest = true;
	}
};

// The screen (registre_ui): its state and edits, its keyboard, its mouse, its drawing. They need the module above.
#include "RegistreScreen.hpp"
#include "RegistreScreenKeys.hpp"
#include "RegistreScreenMouse.hpp"
#include "RegistreScreenDraw.hpp"

struct REGISTREWidget : BidooWidget {
	registre_ui::RegistreScreen *screen = nullptr;
	float lastCommit = 0.f, lastGo = 0.f;

	REGISTREWidget(REGISTRE *module) {
		using namespace registre_ui;
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/REGISTRE.svg"));
		theme::addScrews(this);

		const float w = box.size.x;
		const int n = 20;              // jack and button columns, as tools/panels/registre.py N
		auto at = [&](float i, float k) { return theme::jackAt(i, n, k, w); };

		screen = new RegistreScreen;
		screen->module = module;
		screen->box = theme::screen(1, w);
		addChild(screen);

		const int ins[6] = {REGISTRE::CLOCK_INPUT, REGISTRE::RESET_INPUT, REGISTRE::RUN_INPUT, REGISTRE::TRANSPOSE_INPUT,
			REGISTRE::PART_INPUT, REGISTRE::GO_INPUT};
		for (int i = 0; i < 6; i++)
			addInput(theme::input<PJ301MPort>(at(i, 1), module, ins[i]));
		// buttons: RUN, GO, HOLD, COMMIT on row 1, REC on row 0 (registre.py BUTTONS)
		const int buttons[5] = {REGISTRE::RUN_PARAM, REGISTRE::GO_PARAM, REGISTRE::HOLD_PARAM, REGISTRE::COMMIT_PARAM, REGISTRE::PUNCH_PARAM};
		const float bcol[5] = {6, 7, 8, 9, 19}, brow[5] = {1, 1, 1, 1, 0};
		for (int i = 0; i < 5; i++) {
			RegistreButton *b = theme::param<RegistreButton>(at(bcol[i], brow[i]), module, buttons[i]);   // the jacks' columns: REC under POLY G
			if (module && buttons[i] == REGISTRE::GO_PARAM)
				b->lit = [=]() { return module->engine.shownPending.load() >= 0; };
			if (module && buttons[i] == REGISTRE::COMMIT_PARAM)
				b->lit = [=]() { return module->engine.shownCommitPending.load(); };
			if (module && buttons[i] == REGISTRE::PUNCH_PARAM)
				b->lit = [=]() { return module->engine.shownRecording.load(); };
			addParam(b);
		}
		for (int c = 0; c < kChannels; c++) {
			addInput(theme::input<PJ301MPort>(at(10 + c, 1), module, REGISTRE::MOD_CV_INPUTS + c));
			addInput(theme::input<PJ301MPort>(at(13 + c, 1), module, REGISTRE::MOD_GATE_INPUTS + c));
		}
		addOutput(theme::output<PJ301MPort>(at(17, 1), module, REGISTRE::POLY_A_OUTPUT));
		addOutput(theme::output<PJ301MPort>(at(18, 1), module, REGISTRE::POLY_B_OUTPUT));
		addOutput(theme::output<PJ301MPort>(at(19, 1), module, REGISTRE::POLY_GATE_OUTPUT));
		for (int t = 0; t < kTracks; t++) {
			addOutput(theme::output<PJ301MPort>(at(3 * t, 0), module, REGISTRE::A_OUTPUTS + t));
			addOutput(theme::output<PJ301MPort>(at(3 * t + 1, 0), module, REGISTRE::B_OUTPUTS + t));
			addOutput(theme::output<PJ301MPort>(at(3 * t + 2, 0), module, REGISTRE::GATE_OUTPUTS + t));
		}
		const int recs[7] = {REGISTRE::REC_A_INPUT, REGISTRE::REC_B_INPUT, REGISTRE::REC_GATE_INPUT, REGISTRE::REC_DUR_INPUT,
			REGISTRE::REC_INSERT_INPUT, REGISTRE::REC_DELETE_INPUT, REGISTRE::PUNCH_INPUT};
		for (int i = 0; i < 7; i++)
			addInput(theme::input<PJ301MPort>(at(12 + i, 0), module, recs[i]));
	}

	// The buttons that act on the document, and the recorded events, are read here, on the UI thread
	void step() override {
		REGISTRE *m = dynamic_cast<REGISTRE *>(module);
		if (m) {
			const bool hold = m->params[REGISTRE::HOLD_PARAM].getValue() > 0.5f;
			if (hold != m->hold)
				m->setHold(hold);
			const float c = m->params[REGISTRE::COMMIT_PARAM].getValue();
			if (c > 0.5f && lastCommit <= 0.5f && m->hold)
				m->commit();
			lastCommit = c;
			const float g = m->params[REGISTRE::GO_PARAM].getValue();
			if (g > 0.5f && lastGo <= 0.5f)
				m->engine.uiGoPart = m->uiPart.load();
			lastGo = g;
			std::lock_guard<std::recursive_mutex> lock(m->docMutex);
			m->drainRecording();
		}
		BidooWidget::step();
	}

	void appendContextMenu(Menu *menu) override {
		BidooWidget::appendContextMenu(menu);
		REGISTRE *m = dynamic_cast<REGISTRE *>(module);
		if (!m)
			return;
		menu->addChild(new MenuSeparator);
		menu->addChild(createIndexSubmenuItem("Part transition", {"First: when the first track ends its loop", "Last: once every track has ended one", "Now: at once, without reset"},
			[=]() { return (size_t)m->doc->transition; },
			[=](size_t i) { m->edit("transition", 0, [&](Editor &ed) { ed.s.transition = (uint8_t)i; }); }));
		menu->addChild(createIndexSubmenuItem("Reset at the end of", {"Nothing: at once", "A step", "A pattern", "A loop"},
			[=]() { return (size_t)m->doc->resetAt; },
			[=](size_t i) { m->edit("reset timing", 0, [&](Editor &ed) { ed.s.resetAt = (uint8_t)i; }); }));
		menu->addChild(createIndexSubmenuItem("Reset timed by track", {"1", "2", "3", "4"},
			[=]() { return (size_t)m->doc->resetTrack; },
			[=](size_t i) { m->edit("reset timing", 0, [&](Editor &ed) { ed.s.resetTrack = (uint8_t)i; }); }));
		menu->addChild(createIndexSubmenuItem("Commit (HOLD) at the end of", {"Nothing: at once", "A step", "A pattern", "A loop"},
			[=]() { return (size_t)m->commitAt; }, [=](size_t i) { m->commitAt = (int)i; }));
		menu->addChild(createIndexSubmenuItem("Commit timed by track", {"1", "2", "3", "4"},
			[=]() { return (size_t)m->commitTrack; }, [=](size_t i) { m->commitTrack = (int)i; }));
		menu->addChild(createMenuItem("Clear every part's loops and reset steps", "", [=]() {
			m->edit("clear parts", 0, [&](Editor &ed) { for (auto &p : ed.s.parts) p = Part(); });
		}));
		menu->addChild(new MenuSeparator);
		menu->addChild(createMenuItem("Import a MIDI file (channels 1-4 to tracks 1-4)...", "", [=]() {
			osdialog_filters *filters = osdialog_filters_parse("MIDI file:mid,midi,smf");
			char *path = osdialog_file(OSDIALOG_OPEN, nullptr, nullptr, filters);
			osdialog_filters_free(filters);
			if (!path)
				return;
			const std::string p = path;
			std::free(path);
			if (!m->importMidiFile(p))
				osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK, "rEgIStRE: no notes on channels 1 to 4 in this file, or it is not a MIDI file.");
		}));
		static const int ppbs[6] = {1, 2, 4, 8, 12, 24};
		menu->addChild(createIndexSubmenuItem("MIDI import: clock pulses per beat", {"1", "2", "4 (16th notes)", "8", "12", "24"},
			[=]() { for (int i = 0; i < 6; i++) if (ppbs[i] == m->midiPulsesPerBeat) return (size_t)i; return (size_t)2; },
			[=](size_t i) { m->midiPulsesPerBeat = ppbs[i]; }));
		menu->addChild(createIndexSubmenuItem("MIDI import: beats per bar (a pattern a bar)", {"1", "2", "3", "4", "5", "6", "7", "8"},
			[=]() { return (size_t)clamp(m->midiBeatsPerBar - 1, 0, 7); }, [=](size_t i) { m->midiBeatsPerBar = (int)i + 1; }));
		menu->addChild(new MenuSeparator);
		menu->addChild(createSubmenuItem("Keyboard (click the screen first)", "", [=](Menu *sub) {
			static const char *lines[] = {
				"Arrows: move, Shift: select, Home/End, PgUp/PgDn: pattern, Tab: track",
				"0-9 then Enter: type a value (Esc cancels); + - one, * / twelve",
				RACK_MOD_CTRL_NAME "+Up/Down: change; Alt+Left/Right: swing (move the step's end)",
				"i / Insert: insert after, Shift: before; k: split; Delete: delete",
				RACK_MOD_CTRL_NAME "+C X V D: copy, cut, paste after, duplicate; +Shift+V: paste over",
				RACK_MOD_CTRL_NAME "+A: the pattern, again: the track",
				"n: new pattern, Shift+n: split pattern, j: join, " RACK_MOD_CTRL_NAME "+Delete: delete pattern",
				"s: smooth, t: ratchet, e: in the shown group, Enter: toggle a flag row",
				"[ ]: loop start / end, l: loop selection (or pattern), Shift+l: clear, p: reset step",
				"m: MATH, Shift+m: inverted, r: reverse the row, < >: rotate it",
				"Space: run, f: follow, h: hold, Enter: commit, g: go (cue the part), a: arm the track",
				RACK_MOD_CTRL_NAME "+Z: undo",
			};
			for (const char *l : lines)
				sub->addChild(createMenuLabel(l));
		}));
	}
};

Model *modelREGISTRE = createModel<REGISTRE, REGISTREWidget>("REGISTRE");
