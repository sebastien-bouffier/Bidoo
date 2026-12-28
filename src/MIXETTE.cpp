// mIXeTTe: a DJ mixer for playing live. 16 stereo tracks, each with one filter knob (its centre leaves the sound
// intact) whose type is picked on the screen, three aux buses with their returns, a crossfader with A / THRU / B
// per track, cue to the phones, mutes that can wait for the clock, and the same filter on the main output.
// The sound is made in MixetteEngine (no Rack in it, so it is tested alone); this file is the Rack module and its panel.
#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "MixetteEngine.hpp"

using namespace std;

struct MIXETTE : BidooModule {
	static constexpr int kTracks = mixette::kTracks;
	static constexpr int kAux = mixette::kAux;

	enum ParamIds {
		LEVEL_PARAMS,
		FILTER_PARAMS = LEVEL_PARAMS + kTracks,
		TYPE_PARAMS = FILTER_PARAMS + kTracks,     // set from the screen; a param, so that it is saved and undone like the rest
		AUX_PARAMS = TYPE_PARAMS + kTracks,        // track * 3 + bus
		ASSIGN_PARAMS = AUX_PARAMS + kTracks * kAux,
		CUE_PARAMS = ASSIGN_PARAMS + kTracks,
		MUTE_PARAMS = CUE_PARAMS + kTracks,
		PRE_PARAMS = MUTE_PARAMS + kTracks,
		RETURN_PARAMS = PRE_PARAMS + kAux,
		MFILTER_PARAM = RETURN_PARAMS + kAux,
		MTYPE_PARAM,
		MRES_PARAM,
		TRES_PARAM,
		MAIN_PARAM,
		CUEMIX_PARAM,
		PHONES_PARAM,
		CURVE_PARAM,
		SYNC_PARAM,
		XFADE_PARAM,
		PAN_PARAMS,
		COMP_PARAMS = PAN_PARAMS + kTracks,   // 2.7.22's compressors, after every older id
		NUM_PARAMS = COMP_PARAMS + kTracks
	};
	enum InputIds {
		IN_L_INPUTS,
		IN_R_INPUTS = IN_L_INPUTS + kTracks,
		RETURN_L_INPUTS = IN_R_INPUTS + kTracks,
		RETURN_R_INPUTS = RETURN_L_INPUTS + kAux,
		LEVELS_INPUT = RETURN_R_INPUTS + kAux,
		FILTERS_INPUT,
		MUTES_INPUT,
		XFADE_INPUT,
		MFILTER_INPUT,
		CLOCK_INPUT,
		PANS_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		SEND_L_OUTPUTS,
		SEND_R_OUTPUTS = SEND_L_OUTPUTS + kAux,
		PHONES_L_OUTPUT = SEND_R_OUTPUTS + kAux,
		PHONES_R_OUTPUT,
		MAIN_L_OUTPUT,
		MAIN_R_OUTPUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		GR_LIGHTS,
		NUM_LIGHTS = GR_LIGHTS + kTracks
	};

	mixette::Engine engine;
	mixette::Controls controls;
	mixette::Frame frame;
	dsp::SchmittTrigger clockTrigger;
	int phase = 0;
	bool tick = false;
	bool returnOn[kAux] = {};
	bool returnStereo[kAux] = {};
	// for the panel: what the MUTES cable holds muted now
	bool gateMuted[kTracks] = {};

	// the options of the menu
	bool cueSolo = false;
	bool splitCue = false;
	bool softLimit = true;
	bool ladderHigh = false;
	// the 16 compressors share their character and their attack and release
	int compCharacter = mixette::kCompVca;
	int compTimes = mixette::kCompMedium;
	bool compAutoGain = true; // a patch saved before the option had the makeup: it loads with it on
	int lightPhase = 0;

	MIXETTE() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		std::vector<std::string> types;
		for (int t = 0; t < mixette::kTypes; t++)
			types.push_back(mixette::typeName(t));
		for (int i = 0; i < kTracks; i++) {
			const std::string n = std::to_string(i + 1);
			// the fader's gain is its position squared: 40 log10 (position) dB
			configParam(LEVEL_PARAMS + i, 0.f, 1.f, 0.75f, "Track " + n + " level", " dB", -10.f, 40.f);
			configParam(FILTER_PARAMS + i, -1.f, 1.f, 0.f, "Track " + n + " filter (centre: off)", "%", 0.f, 100.f);
			// equal power, the centre at 0 dB: a mono track moves between the sides, a stereo one leans (a balance)
			configParam(PAN_PARAMS + i, -1.f, 1.f, 0.f, "Track " + n + " pan: from left to right", "%", 0.f, 100.f);
			// one knob lowers the threshold and raises the ratio together; the makeup (auto gain) keeps the loudness
			configParam(COMP_PARAMS + i, 0.f, 1.f, 0.f, "Track " + n + " compressor (0: off)", "%", 0.f, 100.f);
			configLight(GR_LIGHTS + i, "Track " + n + " compressor gain reduction (full at 6 dB)");
			configSwitch(TYPE_PARAMS + i, 0.f, mixette::kTypes - 1.f, 0.f, "Track " + n + " filter type", types);
			for (int j = 0; j < kAux; j++)
				configParam(AUX_PARAMS + i * kAux + j, 0.f, 1.f, 0.f, "Track " + n + " to aux " + std::to_string(j + 1), " dB", -10.f, 40.f);
			configSwitch(ASSIGN_PARAMS + i, 0.f, 2.f, 1.f, "Track " + n + " crossfader side", {"A", "Thru", "B"});
			configSwitch(CUE_PARAMS + i, 0.f, 1.f, 0.f, "Track " + n + " cue (to the phones)", {"Off", "On"});
			configSwitch(MUTE_PARAMS + i, 0.f, 1.f, 0.f, "Track " + n + " mute", {"Off", "On"});
			// a random patch leaves the sides, the cues and the mutes alone
			paramQuantities[ASSIGN_PARAMS + i]->randomizeEnabled = false;
			paramQuantities[CUE_PARAMS + i]->randomizeEnabled = false;
			paramQuantities[MUTE_PARAMS + i]->randomizeEnabled = false;
			configInput(IN_L_INPUTS + i, "Track " + n + " left (mono when alone)");
			configInput(IN_R_INPUTS + i, "Track " + n + " right");
		}
		for (int j = 0; j < kAux; j++) {
			const std::string n = std::to_string(j + 1);
			configSwitch(PRE_PARAMS + j, 0.f, 1.f, 0.f, "Aux " + n + " sends", {"After the fader", "Before the fader"});
			configParam(RETURN_PARAMS + j, 0.f, 1.f, 1.f, "Aux " + n + " return level", " dB", -10.f, 40.f);
			paramQuantities[PRE_PARAMS + j]->randomizeEnabled = false;
			configOutput(SEND_L_OUTPUTS + j, "Aux " + n + " send left");
			configOutput(SEND_R_OUTPUTS + j, "Aux " + n + " send right");
			configInput(RETURN_L_INPUTS + j, "Aux " + n + " return left (mono when alone)");
			configInput(RETURN_R_INPUTS + j, "Aux " + n + " return right");
		}
		configParam(MFILTER_PARAM, -1.f, 1.f, 0.f, "Main filter (centre: off)", "%", 0.f, 100.f);
		configSwitch(MTYPE_PARAM, 0.f, mixette::kTypes - 1.f, 0.f, "Main filter type", types);
		configParam(MRES_PARAM, 0.f, 1.f, 0.3f, "Main filter resonance", "%", 0.f, 100.f);
		configParam(TRES_PARAM, 0.f, 1.f, 0.3f, "Track filters resonance", "%", 0.f, 100.f);
		// unity at 0.7071, 6 dB above it at the top
		configParam(MAIN_PARAM, 0.f, 1.f, 0.7071f, "Main level", " dB", -10.f, 40.f, 6.0206f);
		configParam(CUEMIX_PARAM, 0.f, 1.f, 0.f, "Phones: from cue to main", "%", 0.f, 100.f);
		configParam(PHONES_PARAM, 0.f, 1.f, 0.7071f, "Phones level", " dB", -10.f, 40.f, 6.0206f);
		configParam(CURVE_PARAM, 0.f, 1.f, 0.f, "Crossfader curve: from blend to cut", "%", 0.f, 100.f);
		configSwitch(SYNC_PARAM, 0.f, 1.f, 0.f, "Mute, cue and A / B wait for the next clock", {"Off", "On"});
		configParam(XFADE_PARAM, 0.f, 1.f, 0.5f, "Crossfader: from A to B", "%", 0.f, 100.f);
		paramQuantities[MAIN_PARAM]->randomizeEnabled = false;
		paramQuantities[PHONES_PARAM]->randomizeEnabled = false;
		paramQuantities[SYNC_PARAM]->randomizeEnabled = false;
		configInput(LEVELS_INPUT, "Track levels (polyphonic: channel n scales track n, 0 to 10 V)");
		configInput(FILTERS_INPUT, "Track filters (polyphonic: channel n moves track n's knob, +/-5 V)");
		configInput(PANS_INPUT, "Track pans (polyphonic: channel n moves track n's knob, +/-5 V)");
		configInput(MUTES_INPUT, "Track mutes (polyphonic: a gate on channel n mutes track n)");
		configInput(XFADE_INPUT, "Crossfader (+/-5 V)");
		configInput(MFILTER_INPUT, "Main filter (+/-5 V)");
		configInput(CLOCK_INPUT, "Clock (for SYNC)");
		configOutput(PHONES_L_OUTPUT, "Phones left");
		configOutput(PHONES_R_OUTPUT, "Phones right");
		configOutput(MAIN_L_OUTPUT, "Main left");
		configOutput(MAIN_R_OUTPUT, "Main right");
		std::memset(&frame, 0, sizeof(frame));
		engine.prepare(44100.0); // Rack gives its own rate when it adds the module (onSampleRateChange)
	}

	void onSampleRateChange(const SampleRateChangeEvent &e) override {
		engine.prepare(e.sampleRate);
		phase = 0;
	}

	void onReset(const ResetEvent &e) override {
		BidooModule::onReset(e);
		cueSolo = false;
		splitCue = false;
		softLimit = true;
		ladderHigh = false;
		compCharacter = mixette::kCompVca;
		compTimes = mixette::kCompMedium;
		compAutoGain = true;
		engine.reset();
		phase = 0;
		tick = false;
	}

	json_t *dataToJson() override {
		json_t *rootJ = BidooModule::dataToJson();
		json_object_set_new(rootJ, "cueSolo", json_boolean(cueSolo));
		json_object_set_new(rootJ, "splitCue", json_boolean(splitCue));
		json_object_set_new(rootJ, "softLimit", json_boolean(softLimit));
		json_object_set_new(rootJ, "ladderHigh", json_boolean(ladderHigh));
		json_object_set_new(rootJ, "compCharacter", json_integer(compCharacter));
		json_object_set_new(rootJ, "compTimes", json_integer(compTimes));
		json_object_set_new(rootJ, "compAutoGain", json_boolean(compAutoGain));
		return rootJ;
	}

	void dataFromJson(json_t *rootJ) override {
		BidooModule::dataFromJson(rootJ);
		// a key that is missing or is not a boolean leaves the option as it is
		json_t *j = json_object_get(rootJ, "cueSolo");
		if (json_is_boolean(j))
			cueSolo = json_is_true(j);
		j = json_object_get(rootJ, "splitCue");
		if (json_is_boolean(j))
			splitCue = json_is_true(j);
		j = json_object_get(rootJ, "softLimit");
		if (json_is_boolean(j))
			softLimit = json_is_true(j);
		j = json_object_get(rootJ, "ladderHigh");
		if (json_is_boolean(j))
			ladderHigh = json_is_true(j);
		j = json_object_get(rootJ, "compAutoGain");
		if (json_is_boolean(j))
			compAutoGain = json_is_true(j);
		// the same for the compressors' settings, and one out of range is brought back into it
		j = json_object_get(rootJ, "compCharacter");
		if (json_is_integer(j))
			compCharacter = clamp((int) json_integer_value(j), 0, mixette::kCompCharacters - 1);
		j = json_object_get(rootJ, "compTimes");
		if (json_is_integer(j))
			compTimes = clamp((int) json_integer_value(j), 0, mixette::kCompTimesCount - 1);
	}

	int typeOf(int param) {
		return clamp((int) std::round(params[param].getValue()), 0, mixette::kTypes - 1);
	}

	// Every 16 samples: the panel, the CVs and which jacks are patched. The engine smooths all of it.
	void readControls() {
		mixette::Controls &c = controls;
		const int levels = inputs[LEVELS_INPUT].getChannels();
		const int filters = inputs[FILTERS_INPUT].getChannels();
		const int pans = inputs[PANS_INPUT].getChannels();
		const int mutes = inputs[MUTES_INPUT].getChannels();
		for (int t = 0; t < kTracks; t++) {
			const bool left = inputs[IN_L_INPUTS + t].isConnected();
			const bool right = inputs[IN_R_INPUTS + t].isConnected();
			c.connected[t] = left || right;
			c.stereo[t] = right;
			if (!c.connected[t])
				frame.in[t][0] = 0.f;
			if (!right)
				frame.in[t][1] = 0.f;
			float level = params[LEVEL_PARAMS + t].getValue();
			if (t < levels)
				level *= clamp(inputs[LEVELS_INPUT].getVoltage(t) * 0.1f, 0.f, 1.f);
			c.level[t] = level;
			float knob = params[FILTER_PARAMS + t].getValue();
			if (t < filters)
				knob += inputs[FILTERS_INPUT].getVoltage(t) * 0.2f;
			c.filter[t] = clamp(knob, -1.f, 1.f);
			float pan = params[PAN_PARAMS + t].getValue();
			if (t < pans)
				pan += inputs[PANS_INPUT].getVoltage(t) * 0.2f;
			c.pan[t] = clamp(pan, -1.f, 1.f);
			c.type[t] = typeOf(TYPE_PARAMS + t);
			c.comp[t] = params[COMP_PARAMS + t].getValue();
			for (int j = 0; j < kAux; j++)
				c.aux[t][j] = params[AUX_PARAMS + t * kAux + j].getValue();
			c.assign[t] = clamp((int) std::round(params[ASSIGN_PARAMS + t].getValue()), 0, 2);
			c.mute[t] = params[MUTE_PARAMS + t].getValue() > 0.5f;
			c.cue[t] = params[CUE_PARAMS + t].getValue() > 0.5f;
			c.muteGate[t] = t < mutes && inputs[MUTES_INPUT].getVoltage(t) >= 1.f;
			gateMuted[t] = c.muteGate[t];
		}
		for (int j = 0; j < kAux; j++) {
			c.pre[j] = params[PRE_PARAMS + j].getValue() > 0.5f;
			c.ret[j] = params[RETURN_PARAMS + j].getValue();
			returnStereo[j] = inputs[RETURN_R_INPUTS + j].isConnected();
			returnOn[j] = returnStereo[j] || inputs[RETURN_L_INPUTS + j].isConnected();
			if (!returnOn[j])
				frame.ret[j][0] = frame.ret[j][1] = 0.f;
		}
		c.masterFilter = clamp(params[MFILTER_PARAM].getValue() + inputs[MFILTER_INPUT].getVoltage() * 0.2f, -1.f, 1.f);
		c.masterType = typeOf(MTYPE_PARAM);
		c.masterRes = params[MRES_PARAM].getValue();
		c.trackRes = params[TRES_PARAM].getValue();
		c.main = params[MAIN_PARAM].getValue();
		c.cueMix = params[CUEMIX_PARAM].getValue();
		c.phones = params[PHONES_PARAM].getValue();
		c.curve = params[CURVE_PARAM].getValue();
		// +/-5 V is the whole travel from the middle
		c.xfade = clamp(params[XFADE_PARAM].getValue() + inputs[XFADE_INPUT].getVoltage() * 0.1f, 0.f, 1.f);
		c.sync = params[SYNC_PARAM].getValue() > 0.5f && inputs[CLOCK_INPUT].isConnected();
		c.tick = tick;
		tick = false;
		c.cueSolo = cueSolo;
		c.splitCue = splitCue;
		c.softLimit = softLimit;
		c.ladderHigh = ladderHigh;
		c.compCharacter = compCharacter;
		c.compTimes = compTimes;
		c.compAutoGain = compAutoGain;
		engine.control(c);
	}

	void process(const ProcessArgs &args) override {
		if (clockTrigger.process(inputs[CLOCK_INPUT].getVoltage(), 0.1f, 1.f))
			tick = true;
		if (phase == 0) {
			readControls();
			// the gain-reduction lights, every 16 control blocks: up at once, down slowly
			if (++lightPhase >= 16) {
				lightPhase = 0;
				const float dt = args.sampleTime * mixette::kBlock * 16.f;
				for (int t = 0; t < kTracks; t++)
					lights[GR_LIGHTS + t].setBrightnessSmooth(clamp(engine.trackGr[t] / 6.f, 0.f, 1.f), dt);
			}
		}
		if (++phase >= mixette::kBlock)
			phase = 0;

		for (int t = 0; t < kTracks; t++) {
			if (!controls.connected[t])
				continue;
			frame.in[t][0] = inputs[IN_L_INPUTS + t].getVoltageSum();
			if (controls.stereo[t])
				frame.in[t][1] = inputs[IN_R_INPUTS + t].getVoltageSum();
		}
		for (int j = 0; j < kAux; j++) {
			if (!returnOn[j])
				continue;
			const float left = inputs[RETURN_L_INPUTS + j].getVoltageSum();
			frame.ret[j][0] = left;
			frame.ret[j][1] = returnStereo[j] ? inputs[RETURN_R_INPUTS + j].getVoltageSum() : left;
		}

		engine.process(frame);

		for (int j = 0; j < kAux; j++) {
			outputs[SEND_L_OUTPUTS + j].setVoltage(frame.send[j][0]);
			outputs[SEND_R_OUTPUTS + j].setVoltage(frame.send[j][1]);
		}
		outputs[PHONES_L_OUTPUT].setVoltage(frame.phones[0]);
		outputs[PHONES_R_OUTPUT].setVoltage(frame.phones[1]);
		outputs[MAIN_L_OUTPUT].setVoltage(frame.main[0]);
		outputs[MAIN_R_OUTPUT].setVoltage(frame.main[1]);
	}
};

// ---- The panel's own widgets

// What a button shows: what plays now. While SYNC holds a press for the next clock, it blinks.
static bool mixetteShown(bool wanted, bool playing) {
	if (wanted == playing)
		return playing;
	return std::fmod(system::getTime(), 0.25) < 0.125;
}

// The type of a filter, set from a screen: one undo step, like a knob's.
static void mixetteSetType(MIXETTE *module, int param, int type) {
	engine::ParamQuantity *pq = module->paramQuantities[param];
	const float before = pq->getValue();
	pq->setValue((float) type);
	const float after = pq->getValue();
	if (after == before)
		return;
	history::ParamChange *h = new history::ParamChange;
	h->name = "change filter type";
	h->moduleId = module->id;
	h->paramId = param;
	h->oldValue = before;
	h->newValue = after;
	APP->history->push(h);
}

static void mixetteTypeMenu(MIXETTE *module, int param, const std::string &title) {
	ui::Menu *menu = createMenu();
	menu->addChild(createMenuLabel(title));
	for (int t = 0; t < mixette::kTypes; t++)
		menu->addChild(createCheckMenuItem(mixette::typeName(t), "",
			[=]() { return module->typeOf(param) == t; },
			[=]() { mixetteSetType(module, param, t); }));
}

// A click on a screen: the next type (the previous one with Shift), a right click: the list.
static void mixetteTypeClick(MIXETTE *module, int param, const std::string &title, const event::Button &e) {
	if (e.action != GLFW_PRESS)
		return;
	if (e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT)
		mixetteSetType(module, param, (module->typeOf(param) + mixette::kTypes - 1) % mixette::kTypes);
	else if (e.button == GLFW_MOUSE_BUTTON_LEFT)
		mixetteSetType(module, param, (module->typeOf(param) + 1) % mixette::kTypes);
	else if (e.button == GLFW_MOUSE_BUTTON_RIGHT)
		mixetteTypeMenu(module, param, title);
}

// The meters' colours (ACnE's): green, amber from 2.5 V, red at 10 V, where an audio interface clips.
static const NVGcolor kMixetteGreen = nvgRGB(0x1d, 0x9e, 0x75), kMixetteAmber = nvgRGB(0xef, 0x9f, 0x27);
static const NVGcolor kMixetteRed = nvgRGB(0xe2, 0x4b, 0x4a), kMixettePeakLine = nvgRGB(0xe0, 0xe0, 0xe0);

// A meter's peak line: it holds the peak one second, then falls 20 dB a second.
struct MixettePeakHold {
	float peak = 0.f, held = 0.f;

	float update(float v, float dt) {
		if (v >= peak) {
			peak = v;
			held = 0.f;
		}
		else if ((held += dt) > 1.f)
			peak = std::max(v, peak * std::pow(10.f, -20.f * dt / 20.f));
		return peak;
	}
};

// ACnE's level meter (green, amber from -6 dB, red at clipping, a peak line that holds one second), for a float the
// engine keeps: the main output's two meters. Its own copy: ACnE's is local to ACNE.cpp.
struct MixetteMeter : TransparentWidget {
	const float *level = nullptr;
	MixettePeakHold hold;

	// 5 V is 0 dB; the scale runs from -48 dB to +6 dB (10 V, where an audio interface clips)
	static float pos(float v) {
		const float db = 20.f * std::log10(std::max(v, 1e-6f) / 5.f);
		return clamp((db + 48.f) / 54.f, 0.f, 1.f);
	}

	void drawLayer(const DrawArgs &args, int layer) override {
		if (layer != 1) {
			Widget::drawLayer(args, layer);
			return;
		}
		const float w = box.size.x, h = box.size.y;
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0, 0, w, h);
		nvgFillColor(args.vg, nvgRGBA(0, 0, 0, 110));
		nvgFill(args.vg);
		const float v = level ? *level : 0.f;
		const float peak = hold.update(v, APP->window->getLastFrameDuration());
		const float amberAt = pos(2.5f), redAt = pos(10.f) - 0.04f;
		const float p = pos(v);
		auto segment = [&](float from, float to, NVGcolor colour) {
			if (to <= from)
				return;
			nvgBeginPath(args.vg);
			nvgRect(args.vg, 0, h * (1.f - to), w, h * (to - from));
			nvgFillColor(args.vg, colour);
			nvgFill(args.vg);
		};
		segment(0.f, std::min(p, amberAt), kMixetteGreen);
		segment(amberAt, std::min(p, redAt), kMixetteAmber);
		if (v >= 10.f)
			segment(redAt, 1.f, kMixetteRed);
		if (peak > 1e-3f) {
			const float y = h * (1.f - pos(peak));
			nvgBeginPath(args.vg);
			nvgRect(args.vg, 0, std::min(y, h - 1.f), w, 1.f);
			nvgFillColor(args.vg, peak >= 10.f ? kMixetteRed : kMixettePeakLine);
			nvgFill(args.vg);
		}
	}
};

// A track's fader: a long slot that is also the track's meter. The cap slides over the meter's light, and a yellow
// line shows the level a cable in LEVEL holds the track at. The panel prints one scale for the three (the ticks of
// tools/panels/mixette.py): the cap's gain in dB, the yellow line's, and the light in dB under 10 V, where an audio
// interface clips. So the light is drawn on the fader's law (40 log10 of the position), not on the main meters' scale.
struct MixetteFader : app::SliderKnob {
	static constexpr float kSlotWidth = 11.f, kSlotHeight = 102.5f;
	static constexpr float kOverhang = 1.5f;                     // the cap is that much wider than the slot, each side
	static constexpr float kCapHeight = 6.f, kCapMargin = 1.f;   // the cap stops 1 px short of the slot's ends
	static constexpr float kTravel = kSlotHeight - 2.f * kCapMargin - kCapHeight;   // 94.5 px
	static constexpr float kShown = 0.01f;                       // the light shows from 10 mV
	const float *level = nullptr;    // the track's peak after its filter (before its pan and its fader), in volts
	std::function<float()> held;     // the level a LEVEL cable holds the track at, 0 to 1; under 0 without a cable
	MixettePeakHold hold;

	MixetteFader() {
		speed = 2.f; // as Rack's SvgSlider
		box.size = Vec(kSlotWidth + 2.f * kOverhang, kSlotHeight);
	}

	// Where a position of 0 to 1 is in the slot: the cap's centre, the yellow line and the top of the light
	static float yOf(float at) {
		return kSlotHeight - kCapMargin - 0.5f * kCapHeight - kTravel * at;
	}

	// 10 V is the top of the scale
	static float atVolts(float volts) {
		return std::sqrt(clamp(volts * 0.1f, 0.f, 1.f));
	}

	float capY() {
		engine::ParamQuantity *pq = getParamQuantity();
		return yOf(pq ? clamp(pq->getScaledValue(), 0.f, 1.f) : 0.75f);
	}

	// The slot and the cap: they dim with the room, the light and the yellow line do not
	void draw(const DrawArgs &args) override {
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, kOverhang, 0.f, kSlotWidth, kSlotHeight, 1.5f);
		nvgFillColor(args.vg, theme::kScreenBlack);
		nvgFill(args.vg);
		const float y = capY();
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.4f, y - 0.5f * kCapHeight + 0.4f, box.size.x - 0.8f, kCapHeight - 0.8f, 1.5f);
		nvgFillColor(args.vg, theme::kButtonWhite);
		nvgFill(args.vg);
		nvgStrokeColor(args.vg, theme::kScreenBlack);
		nvgStrokeWidth(args.vg, 0.8f);
		nvgStroke(args.vg);
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 1.5f, y - 0.5f, box.size.x - 3.f, 1.f);
		nvgFillColor(args.vg, theme::kScreenBlack);
		nvgFill(args.vg);
	}

	void drawLayer(const DrawArgs &args, int layer) override {
		if (layer != 1) {
			Widget::drawLayer(args, layer);
			return;
		}
		const float capTop = capY() - 0.5f * kCapHeight, capBottom = capTop + kCapHeight;
		// the light from y0 down to y1, but for what the cap hides
		auto bar = [&](float y0, float y1, NVGcolor colour) {
			auto part = [&](float from, float to) {
				if (to <= from)
					return;
				nvgBeginPath(args.vg);
				nvgRect(args.vg, kOverhang + 1.f, from, kSlotWidth - 2.f, to - from);
				nvgFillColor(args.vg, colour);
				nvgFill(args.vg);
			};
			part(y0, std::min(y1, capTop));
			part(std::max(y0, capBottom), y1);
		};
		const float v = level ? *level : 0.f;
		const float peak = hold.update(v, APP->window->getLastFrameDuration());
		const float bottom = kSlotHeight - 1.f, amber = yOf(atVolts(2.5f)), top = yOf(1.f);
		if (v >= kShown) {
			const float y = yOf(atVolts(v));
			bar(std::max(y, amber), bottom, kMixetteGreen);
			bar(y, amber, kMixetteAmber);
			if (v >= 10.f)
				bar(1.f, top, kMixetteRed);   // above the scale's 0
		}
		if (peak >= kShown) {
			const bool clipped = peak >= 10.f;
			const float y = clipped ? 1.5f : yOf(atVolts(peak));
			bar(y - 0.5f, y + 0.5f, clipped ? kMixetteRed : kMixettePeakLine);
		}
		// over the cap too: with 10 V in LEVEL the line is the cap's own
		const float cable = held ? held() : -1.f;
		if (cable >= 0.f) {
			nvgBeginPath(args.vg);
			nvgRect(args.vg, kOverhang, yOf(clamp(cable, 0.f, 1.f)) - 0.8f, kSlotWidth, 1.6f);
			nvgFillColor(args.vg, YELLOW_BIDOO);
			nvgFill(args.vg);
		}
	}
};

// The crossfader: the track faders' slot lying across the master, A on the left and B on the right, with their cap
// turned a quarter. The slot also shows CURVE: its two lines are the gains of A and B over the travel (the engine's
// law, Engine::crossfaderGains), an X for a blend, a flat top with steep ends for a cut. A cable in X-FADE moves the
// sound away from the cap: a yellow line shows where it holds the crossfader, as on the track faders. The centre
// mark and the ticks under the slot are the panel's (tools/panels/mixette.py).
struct MixetteCrossfader : app::SliderKnob {
	static constexpr float kSlotLength = 136.f, kSlotThickness = MixetteFader::kSlotWidth;
	static constexpr float kOverhang = MixetteFader::kOverhang;
	static constexpr float kCapWidth = MixetteFader::kCapHeight, kCapMargin = MixetteFader::kCapMargin;
	static constexpr float kTravel = kSlotLength - 2.f * kCapMargin - kCapWidth;   // 128 px
	static constexpr int kSteps = 128;   // a point of the gain lines a pixel of travel
	std::function<float()> curve;   // CURVE, 0 (blend) to 1 (cut); a blend without a module
	std::function<float()> held;    // where an X-FADE cable holds the crossfader, 0 to 1; under 0 without a cable

	MixetteCrossfader() {
		horizontal = true;
		speed = 2.f; // as Rack's SvgSlider
		box.size = Vec(kSlotLength, kSlotThickness + 2.f * kOverhang);
	}

	// Where a position of 0 (A) to 1 (B) is along the slot: the cap's centre and the yellow line
	static float xOf(float at) {
		return kCapMargin + 0.5f * kCapWidth + kTravel * at;
	}

	// The slot, the gain lines and the cap: they dim with the room, the yellow line does not
	void draw(const DrawArgs &args) override {
		const float top = kOverhang, bottom = kOverhang + kSlotThickness;
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.f, top, kSlotLength, kSlotThickness, 1.5f);
		nvgFillColor(args.vg, theme::kScreenBlack);
		nvgFill(args.vg);
		// full level 2 px under the slot's top, silence 2 px over its bottom
		const float full = top + 2.f, silent = bottom - 2.f;
		const float c = curve ? clamp(curve(), 0.f, 1.f) : 0.f;
		for (int side = 0; side < 2; side++) {
			nvgBeginPath(args.vg);
			for (int i = 0; i <= kSteps; i++) {
				const float at = float(i) / kSteps;
				float a, b;
				mixette::Engine::crossfaderGains(at, c, a, b);
				const float y = silent + (full - silent) * (side ? b : a);
				if (i)
					nvgLineTo(args.vg, xOf(at), y);
				else
					nvgMoveTo(args.vg, xOf(at), y);
			}
			nvgStrokeColor(args.vg, theme::kScreenFrame);
			nvgStrokeWidth(args.vg, 0.8f);
			nvgLineJoin(args.vg, NVG_ROUND);
			nvgStroke(args.vg);
		}
		engine::ParamQuantity *pq = getParamQuantity();
		const float x = xOf(pq ? clamp(pq->getScaledValue(), 0.f, 1.f) : 0.5f);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, x - 0.5f * kCapWidth + 0.4f, 0.4f, kCapWidth - 0.8f, box.size.y - 0.8f, 1.5f);
		nvgFillColor(args.vg, theme::kButtonWhite);
		nvgFill(args.vg);
		nvgStrokeColor(args.vg, theme::kScreenBlack);
		nvgStrokeWidth(args.vg, 0.8f);
		nvgStroke(args.vg);
		nvgBeginPath(args.vg);
		nvgRect(args.vg, x - 0.5f, 1.5f, 1.f, box.size.y - 3.f);
		nvgFillColor(args.vg, theme::kScreenBlack);
		nvgFill(args.vg);
	}

	void drawLayer(const DrawArgs &args, int layer) override {
		if (layer != 1) {
			Widget::drawLayer(args, layer);
			return;
		}
		// over the cap too: with no voltage in X-FADE the line is the cap's own
		const float cable = held ? held() : -1.f;
		if (cable >= 0.f) {
			nvgBeginPath(args.vg);
			nvgRect(args.vg, xOf(clamp(cable, 0.f, 1.f)) - 0.8f, kOverhang, 1.6f, kSlotThickness);
			nvgFillColor(args.vg, YELLOW_BIDOO);
			nvgFill(args.vg);
		}
	}
};

// An aux knob in its bus's colour (ACnE's trimpot takes its colour from its value).
struct MixetteAuxTrimpot : RoundKnob {
	NSVGshape *ring = NULL;
	NSVGshape *interior = NULL;
	unsigned int colour = 0xff75572au;

	MixetteAuxTrimpot() : MixetteAuxTrimpot("res/ComponentLibrary/TrimpotBidoo.svg", "res/ComponentLibrary/MixetteTrimpotBidoo-bg.svg") {}

	MixetteAuxTrimpot(const char *face, const char *back) {
		minAngle = -0.75f * M_PI;
		maxAngle = 0.75f * M_PI;
		setSvg(Svg::load(asset::plugin(pluginInstance, face)));
		bg->setSvg(Svg::load(asset::plugin(pluginInstance, back)));
		// its own copy of the trimpot: draw() recolours the cached SVG, which ACnE's trimpots must not share
		shadow->opacity = 0.0f;
		if (bg->svg && bg->svg->handle && bg->svg->handle->shapes) {
			for (NSVGshape *shape = bg->svg->handle->shapes; shape != NULL; shape = shape->next) {
				const std::string id(shape->id);
				if (id == "bidooKnob")
					ring = shape;
				if (id == "bidooInterior")
					interior = shape;
			}
		}
	}

	void setColour(NVGcolor c) {
		colour = (unsigned int) std::lround(c.r * 255.f) | (unsigned int) std::lround(c.g * 255.f) << 8
			| (unsigned int) std::lround(c.b * 255.f) << 16 | 255u << 24;
	}

	// The shapes belong to the SVG the three aux colours share: they are set right before this knob's framebuffer renders
	void draw(const DrawArgs &args) override {
		if (ring)
			ring->fill.color = colour;
		if (interior)
			interior->fill.color = colour;
		RoundKnob::draw(args);
	}
};

// The strip's small trimpot (5.3 mm against 6.3), for the three aux sends stacked in the strip.
// Its own copy of the background too, which only the small ones recolour.
struct MixetteSmallTrimpot : MixetteAuxTrimpot {
	MixetteSmallTrimpot() : MixetteAuxTrimpot("res/ComponentLibrary/MixetteSmallTrimpot.svg", "res/ComponentLibrary/MixetteSmallTrimpot-bg.svg") {}
};

// A round button with its letter (C for cue, M for mute).
struct MixetteLetterButton : BidooRoundButton {
	std::string letter;

	void draw(const DrawArgs &args) override {
		BidooRoundButton::draw(args);
		std::shared_ptr<Font> font = APP->window->loadFont(asset::system("res/fonts/DejaVuSans.ttf"));
		if (!font || letter.empty())
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgFontSize(args.vg, box.size.x < 13.f ? 7.f : 8.f);
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgFillColor(args.vg, theme::kScreenBlack);
		nvgText(args.vg, box.size.x * 0.5f, box.size.y * 0.5f + 0.5f, letter.c_str(), NULL);
	}
};

// The tracks' screen: one cell per track, its number and its filter's type. The type is dim while the knob is at
// its centre (filter off), the number is dim while nothing is patched.
struct MixetteTrackScreen : OpaqueWidget {
	MIXETTE *module = nullptr;

	int cellAt(float x) const {
		return clamp((int) (x * MIXETTE::kTracks / box.size.x), 0, MIXETTE::kTracks - 1);
	}

	void onButton(const event::Button &e) override {
		if (module && e.action == GLFW_PRESS) {
			const int t = cellAt(e.pos.x);
			mixetteTypeClick(module, MIXETTE::TYPE_PARAMS + t, "Track " + std::to_string(t + 1) + " filter", e);
			e.consume(this);
			return;
		}
		OpaqueWidget::onButton(e);
	}

	void drawLayer(const DrawArgs &args, int layer) override {
		if (layer != 1) {
			Widget::drawLayer(args, layer);
			return;
		}
		std::shared_ptr<Font> font = APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
		if (!font)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_BASELINE);
		const float cell = box.size.x / MIXETTE::kTracks;
		const NVGcolor dim = nvgTransRGBA(theme::kScreenYellow, 95);
		for (int t = 0; t < MIXETTE::kTracks; t++) {
			const float x = cell * (t + 0.5f);
			// in the browser: the look of a patched mixer
			const bool patched = module ? module->controls.connected[t] : true;
			const float knob = module ? module->controls.filter[t] : (t % 3 ? 0.4f : 0.f);
			const int type = module ? module->typeOf(MIXETTE::TYPE_PARAMS + t) : t % mixette::kTypes;
			nvgFontSize(args.vg, 10.f);
			nvgFillColor(args.vg, patched ? theme::kScreenYellow : dim);
			nvgText(args.vg, x, 10.5f, std::to_string(t + 1).c_str(), NULL);
			nvgFontSize(args.vg, 9.f);
			nvgFillColor(args.vg, mixette::Engine::neutral(knob) ? dim : theme::kScreenYellow);
			nvgText(args.vg, x, 20.5f, mixette::typeCode(type), NULL);
		}
	}
};

// The master's screen: the main filter's curve, its type and resonance, and the main output's two meters.
struct MixetteMasterScreen : OpaqueWidget {
	static constexpr int kPoints = 45;
	MIXETTE *module = nullptr;
	float curve[kPoints] = {};
	int drawnType = -1;
	float drawnKnob = 0.f, drawnRes = 0.f;

	void onButton(const event::Button &e) override {
		if (module && e.action == GLFW_PRESS) {
			mixetteTypeClick(module, MIXETTE::MTYPE_PARAM, "Main filter", e);
			e.consume(this);
			return;
		}
		OpaqueWidget::onButton(e);
	}

	void drawLayer(const DrawArgs &args, int layer) override {
		if (layer != 1) {
			Widget::drawLayer(args, layer);
			return;
		}
		const int type = module ? module->typeOf(MIXETTE::MTYPE_PARAM) : mixette::kDj24;
		const float knob = module ? module->controls.masterFilter : -0.45f;
		const float res = module ? clamp(module->params[MIXETTE::MRES_PARAM].getValue(), 0.f, 1.f) : 0.3f;
		if (type != drawnType || knob != drawnKnob || res != drawnRes) {
			for (int i = 0; i < kPoints; i++)
				curve[i] = mixette::Engine::responseDb(type, knob, res, 20.f * std::pow(1000.f, i / (kPoints - 1.f)));
			drawnType = type;
			drawnKnob = knob;
			drawnRes = res;
		}
		// the curve's window: 20 Hz to 20 kHz across, +18 dB to -36 dB down
		const float left = 4.f, top = 3.f, width = 88.f, height = 34.f;
		auto y = [&](float db) { return top + height * clamp((18.f - db) / 54.f, 0.f, 1.f); };
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, left, y(0.f));
		nvgLineTo(args.vg, left + width, y(0.f));
		nvgStrokeColor(args.vg, nvgTransRGBA(theme::kScreenYellow, 60));
		nvgStrokeWidth(args.vg, 0.5f);
		nvgStroke(args.vg);
		nvgBeginPath(args.vg);
		for (int i = 0; i < kPoints; i++) {
			const float x = left + width * i / (kPoints - 1.f);
			if (i == 0)
				nvgMoveTo(args.vg, x, y(curve[i]));
			else
				nvgLineTo(args.vg, x, y(curve[i]));
		}
		nvgStrokeColor(args.vg, mixette::Engine::neutral(knob) ? nvgTransRGBA(theme::kScreenYellow, 95) : theme::kScreenYellow);
		nvgStrokeWidth(args.vg, 1.2f);
		nvgLineJoin(args.vg, NVG_ROUND);
		nvgStroke(args.vg);

		std::shared_ptr<Font> font = APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
		if (!font)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_BASELINE);
		nvgFillColor(args.vg, theme::kScreenYellow);
		const float x = 113.f;
		nvgFontSize(args.vg, 8.f);
		nvgText(args.vg, x, 11.f, "MASTER", NULL);
		nvgFontSize(args.vg, 10.f);
		nvgText(args.vg, x, 22.5f, mixette::typeName(type), NULL);
		nvgFontSize(args.vg, 8.f);
		nvgText(args.vg, x, 33.f, ("RES " + std::to_string((int) std::lround(res * 100.f))).c_str(), NULL);
	}
};

struct MIXETTEWidget : BidooWidget {
	MIXETTEWidget(MIXETTE *module);

	void appendContextMenu(ui::Menu *menu) override {
		BidooWidget::appendContextMenu(menu);
		MIXETTE *module = dynamic_cast<MIXETTE*>(this->module);
		if (!module)
			return;
		menu->addChild(new MenuSeparator());
		menu->addChild(createBoolPtrMenuItem("CUE = solo: a cued track silences the others on MAIN", "", &module->cueSolo));
		menu->addChild(createBoolPtrMenuItem("Split cue: cue in the left ear, main in the right", "", &module->splitCue));
		menu->addChild(createBoolPtrMenuItem("Soft limiter on MAIN", "", &module->softLimit));
		menu->addChild(createBoolPtrMenuItem("LADDER at twice the oversampling (twice its CPU)", "", &module->ladderHigh));
		menu->addChild(new MenuSeparator());
		menu->addChild(createMenuLabel("Track compressors (COMP)"));
		std::vector<std::string> characters, times;
		for (int i = 0; i < mixette::kCompCharacters; i++)
			characters.push_back(mixette::compCharacterName(i));
		for (int i = 0; i < mixette::kCompTimesCount; i++)
			times.push_back(mixette::compTimesName(i));
		menu->addChild(createIndexSubmenuItem("Character", characters,
			[=]() { return (size_t) module->compCharacter; },
			[=](size_t i) { module->compCharacter = (int) i; }));
		menu->addChild(createIndexSubmenuItem("Attack and release", times,
			[=]() { return (size_t) module->compTimes; },
			[=](size_t i) { module->compTimes = (int) i; }));
		menu->addChild(createBoolPtrMenuItem("Auto gain: a makeup set by COMP keeps the loudness", "", &module->compAutoGain));
	}
};

MIXETTEWidget::MIXETTEWidget(MIXETTE *module) {
	setModule(module);
	prepareThemes(asset::plugin(pluginInstance, "res/MIXETTE.svg"));
	theme::addScrews(this);

	// The same numbers as tools/panels/mixette.py. A mixer's strip is denser than the grid's 46 px rows (as ACnE's
	// is), so a strip steps down from its filter knob, and the master's columns step from its first jack's.
	static constexpr float kStripsWidth = 500.f;   // the 16 strips are the grid's columns over the left 500 px
	static constexpr float kFilterY = 73.f;
	// under the filter, in the order the sound goes: COMP and its gain-reduction light, the three sends, the pan, 3 px
	// between the rows; the rows' names are written once, upright, in the panel's left margin
	static constexpr float kToComp = 24.5f, kGrRight = 13.5f;
	static constexpr float kToAux = 44.5f, kAuxPitch = 17.f, kToPan = 98.5f;
	static constexpr float kToAssign = 124.5f;
	// the fader fills the strip's right half from the switch down to the bottom box; its slot is the track's meter.
	// Cue, then mute, are at its left, beside the top of its travel; the scale's numbers are printed under them
	static constexpr float kButtonsLeft = -8.f, kToCue = 143.f, kToMute = 158.f;
	static constexpr float kToFader = 186.75f, kFaderRight = 7.5f;             // the fader's centre: its slot is y 208.5 to 311
	// the number and the two jacks share the bottom row's box, on the strip's line, one gap above, between and below them all
	static constexpr float kTinyJack = 15.f, kNumberCap = 1493.f / 2048.f * 6.5f;
	static constexpr float kInGap = (theme::kBottomBoxBottom - theme::kBottomBoxTop - kNumberCap - 2.f * kTinyJack) / 4.f;
	static constexpr float kToJack = theme::kBottomBoxTop + kInGap + kNumberCap + kInGap + kTinyJack / 2.f - kFilterY;
	static constexpr float kJackPitch = kTinyJack + kInGap, kJackRight = 0.f;
	static constexpr float kLetterButton = 13.f, kPreButton = 14.f;
	static const NVGcolor kAuxColour[MIXETTE::kAux] = {BLUE_BIDOO, GREEN_BIDOO, YELLOW_BIDOO};

	{
		MixetteTrackScreen *screen = new MixetteTrackScreen;
		screen->module = module;
		screen->box = theme::specificRect(theme::kSideMargin, theme::kScreenTop, kStripsWidth - 2.f * theme::kSideMargin, 24.f);
		addChild(screen);
	}

	for (int i = 0; i < MIXETTE::kTracks; i++) {
		const theme::Pos filter = theme::specific(theme::col(i, MIXETTE::kTracks, kStripsWidth), kFilterY);
		addParam(theme::param<BidooSmallBlueKnob>(filter, module, MIXETTE::FILTER_PARAMS + i));
		MixetteAuxTrimpot *comp = theme::param<MixetteAuxTrimpot>(filter.down(kToComp), module, MIXETTE::COMP_PARAMS + i);
		comp->setColour(PINK_BIDOO);
		addParam(comp);
		addChild(theme::light<SmallLight<YellowLight>>(filter.offset(kGrRight, kToComp), module, MIXETTE::GR_LIGHTS + i));
		for (int j = 0; j < MIXETTE::kAux; j++) {
			MixetteSmallTrimpot *aux = theme::param<MixetteSmallTrimpot>(filter.down(kToAux + kAuxPitch * j), module, MIXETTE::AUX_PARAMS + i * MIXETTE::kAux + j);
			aux->setColour(kAuxColour[j]);
			addParam(aux);
		}
		MixetteAuxTrimpot *pan = theme::param<MixetteAuxTrimpot>(filter.down(kToPan), module, MIXETTE::PAN_PARAMS + i);
		pan->setColour(ORANGE_BIDOO);
		addParam(pan);
		addParam(theme::param<CKSSThreeHorizontal>(filter.down(kToAssign), module, MIXETTE::ASSIGN_PARAMS + i));

		const theme::Pos cueAt = filter.offset(kButtonsLeft, kToCue), muteAt = filter.offset(kButtonsLeft, kToMute);
		MixetteLetterButton *cue = createParamCentered<MixetteLetterButton>(cueAt, module, MIXETTE::CUE_PARAMS + i);
		cue->box.size = Vec(kLetterButton, kLetterButton);
		cue->inner = 0.78f;   // room for the letter in the small button
		cue->letter = "C";
		if (module)
			cue->litBy = [=]() { return mixetteShown(module->params[MIXETTE::CUE_PARAMS + i].getValue() > 0.5f, module->engine.effCue[i]); };
		addParam(theme::place(cue, cueAt));

		MixetteLetterButton *mute = createParamCentered<MixetteLetterButton>(muteAt, module, MIXETTE::MUTE_PARAMS + i);
		mute->box.size = Vec(kLetterButton, kLetterButton);
		mute->inner = 0.78f;
		mute->letter = "M";
		if (module)
			mute->litBy = [=]() {
				return module->gateMuted[i] || mixetteShown(module->params[MIXETTE::MUTE_PARAMS + i].getValue() > 0.5f, module->engine.effMute[i]);
			};
		addParam(theme::place(mute, muteAt));

		MixetteFader *fader = theme::param<MixetteFader>(filter.offset(kFaderRight, kToFader), module, MIXETTE::LEVEL_PARAMS + i);
		if (module) {
			fader->level = &module->engine.trackMeter[i];
			fader->held = [=]() { return module->inputs[MIXETTE::LEVELS_INPUT].getChannels() > i ? module->controls.level[i] : -1.f; };
		}
		addParam(fader);

		const theme::Pos jack = filter.offset(kJackRight, kToJack);
		addInput(theme::input<TinyPJ301MPort>(jack, module, MIXETTE::IN_L_INPUTS + i));
		addInput(theme::input<TinyPJ301MPort>(jack.down(kJackPitch), module, MIXETTE::IN_R_INPUTS + i));
	}

	// The master: a block of 154 px on the right, with three families of columns over one span, so that labels
	// either share a line or stand well apart: five jacks across it (the bottom row; the CV row has six between the same outer columns), four knobs
	// between the outer jacks, and the buses' seven columns over the block's whole width, the send box on its right edge.
	static constexpr float kMasterLeft = 496.f, kMasterWidth = 154.f;
	auto jackX = [](int i) { return kMasterLeft + kMasterWidth * (i + 0.5f) / 5.f; };
	const float knobStep = (jackX(4) - jackX(0)) / 3.f;
	auto knobX = [=](int i) { return jackX(0) + knobStep * i; };
	static constexpr float kDotRadius = 5.5f;
	static constexpr float kBusStep = (kMasterWidth + theme::kBoxGap - kDotRadius + kTinyJack / 2.f) / 7.f;
	static constexpr float kBusHalf = kBusStep / 2.f - theme::kBoxGap / 2.f;   // a box's edge beyond its outer jacks
	auto auxX = [](int i) { return kMasterLeft + kMasterWidth - kBusHalf - kBusStep * (6 - i); };   // 0 the dot, 1 PRE, 2 LEVEL, 3-4 return, 5-6 send
	static constexpr float kKnobRowY = 104.f, kKnobRowPitch = 42.f;
	static constexpr float kCrossfaderY = 176.f;
	// the buses' rows count up from their boxes' bottom edge, kBoxGap above the CV row's box
	static constexpr float kAuxLastRowY = theme::kSecondBoxTop - theme::kBoxGap - 11.f, kAuxRowPitch = 19.5f;

	{
		MixetteMasterScreen *screen = new MixetteMasterScreen;
		screen->module = module;
		screen->box = theme::specificRect(kMasterLeft, theme::kScreenTop, kMasterWidth, 40.f);
		addChild(screen);
		for (int i = 0; i < 2; i++) {
			MixetteMeter *meter = new MixetteMeter;
			meter->level = module ? &module->engine.mainMeter[i] : nullptr;
			meter->box = theme::specificRect(kMasterLeft + 135.f + 8.f * i, theme::kScreenTop + 4.f, 5.f, 32.f);
			addChild(meter);
		}
	}

	const theme::Pos knobs = theme::specific(knobX(0), kKnobRowY);
	addParam(theme::param<BidooBlueKnob>(knobs, module, MIXETTE::MFILTER_PARAM));
	addParam(theme::param<BidooSmallBlueKnob>(theme::sameRow(knobs, knobX(1)), module, MIXETTE::MRES_PARAM));
	addParam(theme::param<BidooSmallBlueKnob>(theme::sameRow(knobs, knobX(2)), module, MIXETTE::TRES_PARAM));
	addParam(theme::param<BidooBlueKnob>(theme::sameRow(knobs, knobX(3)), module, MIXETTE::MAIN_PARAM));
	const theme::Pos second = knobs.down(kKnobRowPitch);
	addParam(theme::param<BidooSmallBlueKnob>(second, module, MIXETTE::CUEMIX_PARAM));
	addParam(theme::param<BidooSmallBlueKnob>(theme::sameRow(second, knobX(1)), module, MIXETTE::PHONES_PARAM));
	addParam(theme::param<BidooBlueTrimpot>(theme::sameRow(second, knobX(2)), module, MIXETTE::CURVE_PARAM));
	{
		BidooRoundButton *sync = theme::param<BidooRoundButton>(theme::sameRow(second, knobX(3)), module, MIXETTE::SYNC_PARAM);
		// lit: on; dim while no clock is patched, where it has nothing to wait for
		if (module)
			sync->dimmed = [=]() { return module->params[MIXETTE::SYNC_PARAM].getValue() > 0.5f && !module->inputs[MIXETTE::CLOCK_INPUT].isConnected(); };
		addParam(sync);
	}

	{
		MixetteCrossfader *xfade = theme::param<MixetteCrossfader>(theme::specific(jackX(2), kCrossfaderY), module, MIXETTE::XFADE_PARAM);
		if (module) {
			xfade->curve = [=]() { return module->params[MIXETTE::CURVE_PARAM].getValue(); };
			xfade->held = [=]() { return module->inputs[MIXETTE::XFADE_INPUT].isConnected() ? module->controls.xfade : -1.f; };
		}
		addParam(xfade);
	}

	for (int j = 0; j < MIXETTE::kAux; j++) {
		const theme::Pos row = theme::specific(auxX(1), kAuxLastRowY - kAuxRowPitch * (MIXETTE::kAux - 1 - j));
		BidooRoundButton *pre = createParamCentered<BidooRoundButton>(row, module, MIXETTE::PRE_PARAMS + j);
		pre->box.size = Vec(kPreButton, kPreButton);
		addParam(theme::place(pre, row));
		MixetteAuxTrimpot *level = theme::param<MixetteAuxTrimpot>(theme::sameRow(row, auxX(2)), module, MIXETTE::RETURN_PARAMS + j);
		level->setColour(kAuxColour[j]);
		addParam(level);
		addInput(theme::input<TinyPJ301MPort>(theme::sameRow(row, auxX(3)), module, MIXETTE::RETURN_L_INPUTS + j));
		addInput(theme::input<TinyPJ301MPort>(theme::sameRow(row, auxX(4)), module, MIXETTE::RETURN_R_INPUTS + j));
		addOutput(theme::output<TinyPJ301MPort>(theme::sameRow(row, auxX(5)), module, MIXETTE::SEND_L_OUTPUTS + j));
		addOutput(theme::output<TinyPJ301MPort>(theme::sameRow(row, auxX(6)), module, MIXETTE::SEND_R_OUTPUTS + j));
	}

	static const int kCvInputs[6] = {MIXETTE::LEVELS_INPUT, MIXETTE::PANS_INPUT, MIXETTE::FILTERS_INPUT, MIXETTE::MUTES_INPUT, MIXETTE::XFADE_INPUT, MIXETTE::MFILTER_INPUT};
	for (int i = 0; i < 6; i++)   // six between the outer columns: 2 px between two jacks' rings
		addInput(theme::input<PJ301MPort>(theme::specific(jackX(0) + (jackX(4) - jackX(0)) * i / 5.f, theme::row(1)), module, kCvInputs[i]));
	addInput(theme::input<PJ301MPort>(theme::specific(jackX(0), theme::row(0)), module, MIXETTE::CLOCK_INPUT));
	static const int kOutputs[4] = {MIXETTE::PHONES_L_OUTPUT, MIXETTE::PHONES_R_OUTPUT, MIXETTE::MAIN_L_OUTPUT, MIXETTE::MAIN_R_OUTPUT};
	for (int i = 0; i < 4; i++)
		addOutput(theme::output<PJ301MPort>(theme::specific(jackX(i + 1), theme::row(0)), module, kOutputs[i]));
}

Model *modelMIXETTE = createModel<MIXETTE, MIXETTEWidget>("MIXETTE");
