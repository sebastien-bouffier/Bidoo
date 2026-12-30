#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "dsp/digital.hpp"
#include <iomanip>
#include "osdialog.h"
#include "SliceSampler.hpp"

using namespace std;

struct MAGMA : SlicePresetModule<MAGMA> {
	enum ParamIds {
		START_PARAM,
		LEN_PARAM,
		LOOP_PARAM,
		TUNE_PARAM,
		GATE_PARAM,
		Q_PARAM,
		FREQ_PARAM,
		FILTERTYPE_PARAM,
		CHANNEL_PARAM,
		KILL_PARAM,
		PRESET_PARAM,
		NUM_PARAMS = PRESET_PARAM+4
	};
	enum InputIds {
		TRIG_INPUT,
		GATE_INPUT,
		START_INPUT,
		LEN_INPUT,
		LOOP_INPUT,
		VOCT_INPUT,
		Q_INPUT,
		FREQ_INPUT,
		FILTERTYPE_INPUT,
		KILL_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		POLY_OUTPUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		SAMPLE_LIGHT,
		PRESET_LIGHT = SAMPLE_LIGHT+3,
		NUM_LIGHTS = PRESET_LIGHT+4
	};

	static constexpr bool HAS_FILTER = true;

	MAGMA() {
		configSlices();
	}
};

struct MAGMAWidget : SampleFileWidget<MAGMA> {
	MAGMAWidget(MAGMA *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/MAGMA.svg"));

		theme::addScrews(this);

		// The panel of tools/panels/magma.py: oAi's with four preset buttons. The controls they share are placed in
		// src/SliceSampler.hpp
		sliceSamplerControls(this, module);

		// Preset buttons right of the channel knob, 10 px apart, each light centred on its number (8, 16, 32, 64); the
		// button keeps its old corner relative to its light. Specific: MiniLEDButton with its light, as before, since
		// four BidooRoundButtons (20 px) don't fit 10 px apart beside the knob. The numbers are in tools/panels/magma.py
		const theme::Size kSmallLightSize = {mm2px(2.f), mm2px(2.f)};     // SmallLight
		const theme::Size kMiniButtonSize = {mm2px(1.8f), mm2px(1.8f)};   // MiniLEDButton
		const float kPresetBelow = 10.f;   // PRESET_BELOW in tools/panels/magma.py
		const theme::Pos firstLight = theme::colRow(theme::specificCorner(109, 20, kSmallLightSize), theme::specific(0, 23.562f));   // on the 8
		const float lightTop = firstLight.y - kSmallLightSize.h * 0.5f;
		for (int i = 0; i < 4; i++)
			addParam(theme::param<MiniLEDButton>(theme::specificCorner(109, lightTop + kPresetBelow * i, kMiniButtonSize), module, MAGMA::PRESET_PARAM + i));
		for (int i = 0; i < 4; i++)
			addChild(theme::light<SmallLight<BlueLight>>(theme::specificCorner(109, lightTop + kPresetBelow * i, kSmallLightSize), module, MAGMA::PRESET_LIGHT + i));
	}
};

Model *modelMAGMA = createModel<MAGMA, MAGMAWidget>("MAGMA");
