#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "TiareOscillator.hpp"
#include "Svf.hpp"   // KnobGlide

using namespace std;

using simd::float_4;
using namespace tiare;

struct TIARE : BidooModule {
	enum ParamIds {
		FREQ_PARAM,
		FINE_PARAM,
		MODE_PARAM,
		SYNC_PARAM,
		FM_PARAM,
		PW_PARAM,
		PWM_PARAM,
		DIST_X_PARAM,
		DIST_Y_PARAM,
		NUM_PARAMS
	};
	enum InputIds {
		PITCH_INPUT,
		SYNC_INPUT,
		DIST_X_INPUT,
		DIST_Y_INPUT,
		FM_INPUT,
		PW_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		SIN_OUTPUT,
		TRI_OUTPUT,
		SAW_OUTPUT,
		SQR_OUTPUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		NUM_LIGHTS
	};

	static constexpr float DIST_MIN = 0.01f;
	static constexpr float DIST_MAX = 0.99f;

	int freqFactor = 1;

	// in LFO mode the frequency is divided by freqFactor: the tooltip shows what plays
	struct FreqQuantity : ParamQuantity {
		float factor() {
			TIARE *m = dynamic_cast<TIARE *>(module);
			return m ? (float)m->freqFactor : 1.f;
		}
		float getDisplayValue() override {
			return ParamQuantity::getDisplayValue() / factor();
		}
		void setDisplayValue(float v) override {
			ParamQuantity::setDisplayValue(v * factor());
		}
	};
	// Phase distortion point of channel 1, for the display.
	float displayX = 0.5f;
	float displayY = 0.5f;
	TiareOscillator<float_4> oscillators[4];

	TIARE() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		configSwitch(MODE_PARAM, 0.f, 1.f, 1.f, "Engine mode", {"Digital", "Analog"});
		configSwitch(SYNC_PARAM, 0.f, 1.f, 1.f, "Sync mode", {"Soft", "Hard"});
		configParam<FreqQuantity>(FREQ_PARAM, -54.f, 54.f, 0.f, "Frequency", " Hz", dsp::FREQ_SEMITONE, dsp::FREQ_C4);
		configParam(FINE_PARAM, -1.f, 1.f, 0.f, "Fine frequency");
		configParam(FM_PARAM, 0.f, 1.f, 0.f, "Frequency modulation", "%", 0.f, 100.f);
		configParam(PW_PARAM, 0.01f, 0.99f, 0.5f, "Pulse width", "%", 0.f, 100.f);
		configParam(PWM_PARAM, 0.f, 1.f, 0.f, "Pulse width modulation", "%", 0.f, 100.f);
		configParam(DIST_X_PARAM, DIST_MIN, DIST_MAX, 0.5f, "Phase distortion X", "%", 0.f, 100.f);
		configParam(DIST_Y_PARAM, DIST_MIN, DIST_MAX, 0.5f, "Phase distortion Y", "%", 0.f, 100.f);
		configInput(PITCH_INPUT, "V/O");
		configInput(FM_INPUT, "Frequency modulation");
		configInput(SYNC_INPUT, "Sync");
		configInput(PW_INPUT, "Pulse width modulation (scaled by PWM, 10 V: the whole range)");
		configInput(DIST_X_INPUT, "Phase distortion X (0-10 V, replaces the slider)");
		configInput(DIST_Y_INPUT, "Phase distortion Y (0-10 V, replaces the slider)");
		configOutput(SIN_OUTPUT, "Sine");
		configOutput(TRI_OUTPUT, "Triangle");
		configOutput(SAW_OUTPUT, "Sawtooth");
		configOutput(SQR_OUTPUT, "Square");
	}

	json_t *dataToJson() override {
		json_t *rootJ = BidooModule::dataToJson();
		json_object_set_new(rootJ, "freqFactor", json_integer(freqFactor));
		return rootJ;
	}

	void dataFromJson(json_t *rootJ) override {
		BidooModule::dataFromJson(rootJ);
		json_t *freqFactorJ = json_object_get(rootJ, "freqFactor");
		if (freqFactorJ) {
			freqFactor = json_integer_value(freqFactorJ) == 100 ? 100 : 1;
		}
	}

	// the X / Y sliders glide (a knob moves in steps, one per frame of the UI: the wave jumped at each)
	KnobGlide distGlide[2];

	float_4 distortion(int input, int c, float knob) {
		if (inputs[input].isConnected()) {
			float_4 v = simd::clamp(inputs[input].getPolyVoltageSimd<float_4>(c), 0.f, 10.f);
			return DIST_MIN + v * ((DIST_MAX - DIST_MIN) / 10.f);
		}
		return knob;
	}

	void process(const ProcessArgs &args) override {
		float freqParam = params[FREQ_PARAM].getValue() / 12.f;
		freqParam += dsp::quadraticBipolar(params[FINE_PARAM].getValue()) * 3.f / 12.f;
		float fmParam = dsp::quadraticBipolar(params[FM_PARAM].getValue());
		const float glideK = knobGlideCoef(args.sampleRate);
		const float distXKnob = distGlide[0].step(params[DIST_X_PARAM].getValue(), glideK);
		const float distYKnob = distGlide[1].step(params[DIST_Y_PARAM].getValue(), glideK);

		// as many voices as the widest input, so a poly sync, FM, PW or
		// distortion cable with a mono pitch still plays every voice
		int channels = 1;
		for (int i : {PITCH_INPUT, SYNC_INPUT, FM_INPUT, PW_INPUT, DIST_X_INPUT, DIST_Y_INPUT})
			channels = std::max(channels, inputs[i].getChannels());
		int waves = 0;
		for (int w = 0; w < TIARE_WAVES; w++)
			if (outputs[SIN_OUTPUT + w].isConnected())
				waves |= 1 << w;

		for (int c = 0; c < channels; c += 4) {
			auto* oscillator = &oscillators[c / 4];
			oscillator->channels = std::min(channels - c, 4);
			oscillator->analog = params[MODE_PARAM].getValue() > 0.f;
			oscillator->soft = params[SYNC_PARAM].getValue() <= 0.f;

			float_4 pitch = freqParam;
			pitch += inputs[PITCH_INPUT].getPolyVoltageSimd<float_4>(c);
			if (inputs[FM_INPUT].isConnected()) {
				pitch += fmParam * inputs[FM_INPUT].getPolyVoltageSimd<float_4>(c);
			}
			oscillator->setPitch(pitch, freqFactor);
			oscillator->setPulseWidth(params[PW_PARAM].getValue() + params[PWM_PARAM].getValue() * inputs[PW_INPUT].getPolyVoltageSimd<float_4>(c) / 10.f);
			oscillator->distX = distortion(DIST_X_INPUT, c, distXKnob);
			oscillator->distY = distortion(DIST_Y_INPUT, c, distYKnob);
			if (c == 0) {
				displayX = oscillator->distX[0];
				displayY = oscillator->distY[0];
			}

			oscillator->syncEnabled = inputs[SYNC_INPUT].isConnected();
			oscillator->process(args.sampleTime, inputs[SYNC_INPUT].getPolyVoltageSimd<float_4>(c), waves);

			for (int w = 0; w < TIARE_WAVES; w++) {
				if (waves & (1 << w))
					outputs[SIN_OUTPUT + w].setVoltageSimd(5.f * oscillator->out[w], c);
			}
		}

		for (int w = 0; w < TIARE_WAVES; w++)
			outputs[SIN_OUTPUT + w].setChannels(channels);
	}
};

struct TIAREDisplay : TransparentWidget {
	TIARE *module;
	const float size = 140.f;

	TIAREDisplay() {}

	void setFromMouse(Vec pos) {
		if (!module->inputs[TIARE::DIST_X_INPUT].isConnected())
			module->paramQuantities[TIARE::DIST_X_PARAM]->setValue(clamp(pos.x / size, 0.f, 1.f));
		if (!module->inputs[TIARE::DIST_Y_INPUT].isConnected())
			module->paramQuantities[TIARE::DIST_Y_PARAM]->setValue(clamp(1.f - pos.y / size, 0.f, 1.f));
	}

	// Mouse position in the display, followed here rather than read back from
	// the module, whose display values only update on the next audio sample.
	Vec dragPos;

	void onButton(const event::Button &e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			e.consume(this);
			dragPos = e.pos;
			setFromMouse(dragPos);
		}
	}

	void onDragMove(const event::DragMove &e) override {
		// Follow the mouse, whatever the zoom.
		dragPos = dragPos.plus(e.mouseDelta.div(getAbsoluteZoom()));
		setFromMouse(dragPos);
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			nvgStrokeColor(args.vg, nvgRGBA(0xff, 0xff, 0xff, 0x80));
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, 0, size / 2);
			nvgLineTo(args.vg, size, size / 2);
			nvgMoveTo(args.vg, size / 2, 0);
			nvgLineTo(args.vg, size / 2, size);
			nvgStroke(args.vg);

			// Distortion curve through (X, Y)
			float px = module->displayX * size;
			float py = (1.f - module->displayY) * size;
			nvgStrokeColor(args.vg, nvgRGBA(42, 87, 117, 255));
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, 0, size);
			nvgLineTo(args.vg, px, py);
			nvgLineTo(args.vg, size, 0);
			nvgStroke(args.vg);
			nvgBeginPath(args.vg);
			nvgCircle(args.vg, px, py, 2.5f);
			nvgFillColor(args.vg, nvgRGBA(42, 87, 117, 255));
			nvgFill(args.vg);
		}
		Widget::drawLayer(args, layer);
	}
};

// Thin slider along an edge of the display: a real param widget, so X and Y
// can be typed in, MIDI-mapped and automated. Its marker is placed as the
// display places the curve point (the value across the display's length), so
// both line up whatever the slider's own length and offset.
struct TiareAxisSlider : app::SliderKnob {
	float span = 140.f;   // the display's length
	float offset = 0.f;   // where the slider starts, from the display's start

	void draw(const DrawArgs& args) override {
		engine::ParamQuantity *pq = getParamQuantity();
		float v = pq ? pq->getValue() : 0.5f;
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0, 0, box.size.x, box.size.y);
		nvgFillColor(args.vg, nvgRGBA(0, 0, 0, 0x40));
		nvgFill(args.vg);
		nvgBeginPath(args.vg);
		if (horizontal)
			nvgRect(args.vg, v * span - offset - 1.5f, 0, 3.f, box.size.y);
		else
			nvgRect(args.vg, 0, (1.f - v) * span - offset - 1.5f, box.size.x, 3.f);
		nvgFillColor(args.vg, nvgRGBA(42, 87, 117, 255));
		nvgFill(args.vg);
	}
};

struct moduleModeItem : MenuItem {
	TIARE *module;
	void onAction(const event::Action &e) override {
		module->freqFactor = module->freqFactor == 1 ? 100 : 1;
	}
};

struct TIAREWidget : BidooWidget {

	TIAREWidget(TIARE *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/TIARE.svg"));

		theme::addScrews(this);

		// The panel of tools/panels/tiare.py: the old arrangement, the controls at their old places (specific: they are
		// the panel's picture of the module), the eight jacks on the grid. FM, FREQ and FINE across the top with the mode
		// switches under FM and FINE; the XY screen with its two axis sliders; PW, PWM and the PW jack down the right on
		// the panel's line; the inputs on the second row, the outputs on the bottom row. The anchors are the same in
		// tools/panels/tiare.py.
		const float w = box.size.x;

		// the XY screen and its sliders stay where they were: the PW column holds the right side, and 8 px freed below
		// would not keep it square
		if (module) {
			TIAREDisplay *display = new TIAREDisplay();
			display->module = module;
			display->box = theme::specificRect(5, 119, 140, 140);
			addChild(display);
		}

		// the axis sliders along the screen's bottom and left edges
		TiareAxisSlider *sliderX = createParam<TiareAxisSlider>(Vec(), module, TIARE::DIST_X_PARAM);
		sliderX->box = theme::specificRect(5 + 8, 119 + 140 - 7, 140 - 8, 7);
		sliderX->horizontal = true;
		sliderX->offset = 8.f;
		addParam(sliderX);
		TiareAxisSlider *sliderY = createParam<TiareAxisSlider>(Vec(), module, TIARE::DIST_Y_PARAM);
		sliderY->box = theme::specificRect(5, 119, 7, 140 - 8);
		addParam(sliderY);

		// FM under its label at its old height; FREQ on the panel's centre; FINE and the sync switch are FM and the
		// engine switch mirrored about the centre (they were 0.47 and 1.17 px left of that)
		const theme::Size kCKSSSize = {14.f, 20.64111f};   // CKSS
		const theme::Pos fm = theme::colRow(theme::specific(41.844f, 0), theme::specificCorner(33, 45, theme::kTrimpotSize));
		const theme::Pos mode = theme::specificCorner(30, 80, kCKSSSize);
		addParam(theme::param<CKSS>(mode, module, TIARE::MODE_PARAM));
		addParam(theme::param<CKSS>(theme::sameRow(mode, w - mode.x), module, TIARE::SYNC_PARAM));
		addParam(theme::param<BidooLargeBlueKnob>(theme::sameRow(theme::specificCorner(72, 45, theme::kLargeKnobSize), w * 0.5f), module, TIARE::FREQ_PARAM));
		addParam(theme::param<BidooBlueTrimpot>(theme::sameRow(fm, w - fm.x), module, TIARE::FINE_PARAM));
		addParam(theme::param<BidooBlueTrimpot>(fm, module, TIARE::FM_PARAM));
		// the FM jack: a full jack at the tiny one's old centre, where it fits (clear of FREQ and the switch), on the
		// panel's line from FM; no box: one would run into FREQ
		const theme::Pos fmIn = theme::specificCorner(53, 83, theme::kTinyJackSize);
		addInput(theme::input<PJ301MPort>(fmIn, module, TIARE::FM_INPUT));

		// pulse width, for the square: PW, its modulation amount and input, on the line the panel draws. The jack keeps
		// no box: the column is 17.5 px from the panel's edge, too narrow for one
		const theme::Pos pwCol = theme::specific(162.5f, 0);
		addParam(theme::param<BidooBlueTrimpot>(theme::colRow(pwCol, theme::specificCorner(153.5f, 135, theme::kTrimpotSize)), module, TIARE::PW_PARAM));
		addParam(theme::param<BidooBlueTrimpot>(theme::colRow(pwCol, theme::specificCorner(153.5f, 174, theme::kTrimpotSize)), module, TIARE::PWM_PARAM));
		addInput(theme::input<PJ301MPort>(theme::colRow(pwCol, theme::specificCorner(150.5f, 228, theme::kJackSize)), module, TIARE::PW_INPUT));

		// the jacks: four columns, the inputs on the second row and the outputs on the bottom row
		const int inIds[4] = {TIARE::PITCH_INPUT, TIARE::SYNC_INPUT, TIARE::DIST_X_INPUT, TIARE::DIST_Y_INPUT};
		const int outIds[4] = {TIARE::SIN_OUTPUT, TIARE::TRI_OUTPUT, TIARE::SAW_OUTPUT, TIARE::SQR_OUTPUT};
		for (int i = 0; i < 4; i++) {
			addInput(theme::input<PJ301MPort>(theme::jackAt(i, 4, 1, w), module, inIds[i]));
			addOutput(theme::output<PJ301MPort>(theme::jackAt(i, 4, 0, w), module, outIds[i]));
		}
	}

	void appendContextMenu(Menu *menu) override {
		BidooWidget::appendContextMenu(menu);
		menu->addChild(new MenuSeparator());
		moduleModeItem *modeItem = new moduleModeItem;
		modeItem->text = "Mode: ";
		modeItem->rightText = dynamic_cast<TIARE*>(this->module)->freqFactor == 1 ? "OSC✔ LFO" : "OSC  LFO✔";
		modeItem->module = dynamic_cast<TIARE*>(this->module);
		menu->addChild(modeItem);
	}
};

Model *modelTIARE = createModel<TIARE, TIAREWidget>("TiARE");
