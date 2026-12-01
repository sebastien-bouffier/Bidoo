#pragma once

#include "plugin.hpp"
#include "BidooComponents.hpp"

// HUITre (8 slots) and sAiSOn (16 slots): one pattern controller, written once so that the two cannot drift apart
// again. Only the slot count differs: the same pattern logic (a slot chosen waits for the MEASURE input, at once when
// it is unpatched), the same outputs, menus, saved state, panel layout (sAiSOn is HUITre's panel twice, side by side:
// tools/panels/pattern_launcher.py) and buttons.
//
// The default PTN voltages sit 0.3 V inside the 0.625 V of a pattern: slot n is pattern n on the sequencers that round
// the CV and on those that floor it (HUITre's were 1.25 V apart: it reached patterns 1, 3, 5 ... 15). A saved patch
// keeps its own values: only a new module or a reset knob gets these.
template <int N>
struct PatternLauncher : BidooModule {
	static constexpr int NUM_SLOTS = N;

	enum ParamIds {
		TRIG_PARAM,
		PATTERN_PARAM = TRIG_PARAM + N,
		CV1_PARAM = PATTERN_PARAM + N,
		CV2_PARAM = CV1_PARAM + N,
		MODE_PARAM = CV2_PARAM + N,
		NUM_PARAMS
	};
	enum InputIds {
		MEASURE_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		PATTERN_OUTPUT,
		CV1_OUTPUT,
		CV2_OUTPUT,
		PATTERNTRIG_OUTPUT,
		NUM_OUTPUTS = PATTERNTRIG_OUTPUT + N
	};
	// per slot: red (waiting for the measure), green (taken: sent on PTN, CV1, CV2 and its gate out), blue (unused)
	enum LightIds {
		PATTERN_LIGHT,
		MODE_LIGHT = PATTERN_LIGHT + N * 3,
		NUM_LIGHTS = MODE_LIGHT + 3
	};

	dsp::SchmittTrigger patTriggers[N];
	dsp::SchmittTrigger syncTrigger;
	dsp::SchmittTrigger modeTrigger;
	int currentPattern = 0;
	int nextPattern = 0;
	dsp::PulseGenerator gatePulse;
	bool mode = false;

	dsp::ClockDivider lightDivider;

	PatternLauncher() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		lightDivider.setDivision(16);
		configButton(MODE_PARAM, "Pattern outputs: trigger or gate");
		for (int i = 0; i < N; i++) {
			std::string n = "Pattern " + std::to_string(i + 1);
			configButton(TRIG_PARAM + i, "Select " + n);
			configParam(PATTERN_PARAM + i, 0.0f, 10.0f, 0.625f * i + 0.3f, n + " CV", " V");
			configParam(CV1_PARAM + i, 0.0f, 10.0f, 0.0f, n + " CV 1", " V");
			configParam(CV2_PARAM + i, 0.0f, 10.0f, 0.0f, n + " CV 2", " V");
			configOutput(PATTERNTRIG_OUTPUT + i, n + " trigger (or gate)");
		}
		configInput(MEASURE_INPUT, "Measure (the selection changes on it; unpatched: at once)");
		configOutput(PATTERN_OUTPUT, "Pattern CV (0.625 V per pattern)");
		configOutput(CV1_OUTPUT, "CV 1");
		configOutput(CV2_OUTPUT, "CV 2");
	}

	json_t *dataToJson() override {
		json_t *rootJ = BidooModule::dataToJson();
		json_object_set_new(rootJ, "mode", json_boolean(mode));
		json_object_set_new(rootJ, "currentPattern", json_integer(currentPattern));
		return rootJ;
	}

	void dataFromJson(json_t *rootJ) override {
		BidooModule::dataFromJson(rootJ);
		json_t *modeJ = json_object_get(rootJ, "mode");
		if (modeJ) mode = json_is_true(modeJ);
		if (json_t *patJ = json_object_get(rootJ, "currentPattern"))
			currentPattern = nextPattern = clamp((int)json_integer_value(patJ), 0, N - 1);
	}

	void onReset() override {
		currentPattern = nextPattern = 0;
		mode = false;
	}

	void process(const ProcessArgs &args) override {
		for (int i = 0; i < N; i++) {
			if (patTriggers[i].process(params[TRIG_PARAM + i].getValue()))
				nextPattern = i;
		}

		if (modeTrigger.process(params[MODE_PARAM].getValue()))
			mode = !mode;

		const bool lightsNow = lightDivider.process();
		if (lightsNow) {
			lights[MODE_LIGHT].setBrightness(0);
			lights[MODE_LIGHT + 1].setBrightness(mode ? 1 : 0);
			lights[MODE_LIGHT + 2].setBrightness(mode ? 0 : 1);
		}

		const bool measure = inputs[MEASURE_INPUT].isConnected() ? syncTrigger.process(inputs[MEASURE_INPUT].getVoltage()) : true;
		if (measure && (currentPattern != nextPattern)) {
			currentPattern = nextPattern;
			gatePulse.trigger(1e-3f);
		}
		const bool pulse = gatePulse.process(args.sampleTime);

		for (int i = 0; i < N; i++) {
			const bool current = i == currentPattern;
			if (lightsNow) {
				lights[PATTERN_LIGHT + (i * 3)].setBrightness(!current && i == nextPattern ? 1.0f : 0.0f);
				lights[PATTERN_LIGHT + (i * 3) + 1].setBrightness(current ? 1.0f : 0.0f);
				lights[PATTERN_LIGHT + (i * 3) + 2].setBrightness(0.0f);
			}
			outputs[PATTERNTRIG_OUTPUT + i].setVoltage(current && (mode || pulse) ? 10.0f : 0.0f);
		}

		outputs[PATTERN_OUTPUT].setVoltage(params[PATTERN_PARAM + currentPattern].getValue());
		outputs[CV1_OUTPUT].setVoltage(params[CV1_PARAM + currentPattern].getValue());
		outputs[CV2_OUTPUT].setVoltage(params[CV2_PARAM + currentPattern].getValue());
	}
};

// The panel of tools/panels/pattern_launcher.py: HUITre's 10 HP, twice for sAiSOn. Each half: eight rows of a pattern
// button, the PTN, CV1 and CV2 trimpots and a tiny gate out in a red GATE strip. The gate mode button under the title on
// the left; STEP and the three outputs, one box each, centred on the bottom row. The positions are the same in the .py.
template <int N>
struct PatternLauncherWidget : BidooWidget {
	using M = PatternLauncher<N>;
	static constexpr int kHalves = N / 8;

	PatternLauncherWidget(M *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, N == 8 ? "res/HUITRE.svg" : "res/SAISON.svg"));

		theme::addScrews(this);

		const float w = box.size.x;
		const float kHalf = 150.f;        // one half's width (pattern_launcher.py HALF)

		// The buttons are the house round button, momentary. The pattern buttons: black while not selected, red
		// flashing while the slot waits for the next measure, green once it is taken (sent on PTN, CV1, CV2 and its gate
		// out) and while it plays. From the module's lights.
		auto lit = [=](int lightId) { return module && module->lights[lightId].getBrightness() > 0.5f; };
		auto button = [&](theme::Pos p, int paramId, std::function<bool()> litBy) {
			BidooRoundButton *b = theme::param<BidooRoundButton>(p, module, paramId);
			b->momentary = true;
			b->litBy = litBy;
			addParam(b);
			return b;
		};
		// the bottom row's grid: 4 columns over HUITre, the middle 4 of 8 over sAiSOn
		const int n = 4 * kHalves, i0 = 2 * (kHalves - 1);
		const theme::Pos stepCol = theme::jackAt(0, 4, 0, kHalf);
		// the mode button, lit while the pattern outs give gates: over the left half's buttons, its label under the
		// screw. kModeY is the same in pattern_launcher.py (MODE_Y)
		const float kModeLabelTop = 20.5f;   // its label's capitals, 5.5 px under the screw (pattern_launcher.py MODE_LABEL_TOP)
		const float kModeY = kModeLabelTop + theme::kCaptionCapHeight + theme::kSmallLabelAbove;
		button(theme::sameCol(stepCol, kModeY), M::MODE_PARAM, [=]() { return lit(M::MODE_LIGHT + 1); });

		// the rows, 33 px apart; each from the PTN trimpot's corner, the gate outs in their strip
		const float kRowsDown = 7.f;       // the same in pattern_launcher.py (ROWS_DOWN)
		const float kRowBelow = 33.f;
		const float kTrimpotRight = 27.f;  // from one trimpot to the next
		const theme::Pos ptn = theme::specificCorner(45, 52, theme::kTrimpotSize).down(kRowsDown);
		const theme::Pos gate = theme::specificCorner(130, 0, theme::kTinyJackSize);
		for (int i = 0; i < N; i++) {
			const float x = kHalf * (i / 8);
			const theme::Pos row = ptn.offset(x, kRowBelow * (i % 8));
			const int playing = M::PATTERN_LIGHT + i * 3 + 1, waiting = M::PATTERN_LIGHT + i * 3;
			BidooRoundButton *b = button(theme::colRow(stepCol.right(x), row), M::TRIG_PARAM + i,
				[=]() { return lit(playing) || (lit(waiting) && std::fmod(system::getTime(), 0.5) < 0.25); });
			b->litColorBy = [=]() { return lit(playing) ? componentlibrary::SCHEME_GREEN : componentlibrary::SCHEME_RED; };
			b->unlitColor = theme::kButtonBlack;
			addParam(theme::param<BidooBlueTrimpot>(row, module, M::PATTERN_PARAM + i));
			addParam(theme::param<BidooBlueTrimpot>(row.right(kTrimpotRight), module, M::CV1_PARAM + i));
			addParam(theme::param<BidooBlueTrimpot>(row.right(2.f * kTrimpotRight), module, M::CV2_PARAM + i));
			// tiny: eight full jacks 33 px apart would not fit their column between CV2 and the half's edge
			addOutput(theme::output<TinyPJ301MPort>(theme::colRow(gate.right(x), row), module, M::PATTERNTRIG_OUTPUT + i));
		}

		addInput(theme::input<PJ301MPort>(theme::jackAt(i0, n, 0, w), module, M::MEASURE_INPUT));
		addOutput(theme::output<PJ301MPort>(theme::jackAt(i0 + 1, n, 0, w), module, M::PATTERN_OUTPUT));
		addOutput(theme::output<PJ301MPort>(theme::jackAt(i0 + 2, n, 0, w), module, M::CV1_OUTPUT));
		addOutput(theme::output<PJ301MPort>(theme::jackAt(i0 + 3, n, 0, w), module, M::CV2_OUTPUT));
	}
};
