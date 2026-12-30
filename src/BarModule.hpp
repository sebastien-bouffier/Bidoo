#pragma once
#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "BarCompressor.hpp"

// What BAR (stereo, linked) and MINIBAR (one compressor per channel) share:
// the knobs, the bypass button and its light, the bypass the patch keeps, and
// the readouts the display shows. Each module keeps its ports, its lookahead
// readout and its process.
struct BarModule : BidooModule {
	enum ParamIds {
		THRESHOLD_PARAM,
		RATIO_PARAM,
		ATTACK_PARAM,
		RELEASE_PARAM,
		KNEE_PARAM,
		MAKEUP_PARAM,
		MIX_PARAM,
		LOOKAHEAD_PARAM,
		BYPASS_PARAM,
		NUM_PARAMS
	};
	enum LightIds {
		BYPASS_LIGHT,
		NUM_LIGHTS
	};

	float gaindB = 0.0f, ratio = 1.0f, threshold = 0.0f, knee = 0.0f;
	float attackTime = 10.0f, releaseTime = 10.0f, makeup = 0.0f, mix = 1.0f;

	BarSettings settings;
	dsp::SchmittTrigger bypassTrigger;
	bool bypass = false;
	float bypassAmount = 0.0f;

	// the top of the knob is the limit, shown as the infinity sign
	struct RatioQuantity : ParamQuantity {
		std::string getDisplayValueString() override {
			return getValue() >= getMaxValue() ? "\xE2\x88\x9E" : ParamQuantity::getDisplayValueString();
		}
	};

	// After config(), before the ports. infiniteTop (BAR): the top of the
	// ratio knob is the limit; without it (MINIBAR) the knob stops at 20:1.
	void configKnobs(bool infiniteTop) {
		configParam(THRESHOLD_PARAM, -93.6f, 0.0f, 0.0f, "Threshold", " dB");
		if (infiniteTop)
			configParam<RatioQuantity>(RATIO_PARAM, 1.0f, 20.0f, 1.0f, "Ratio", ":1");
		else
			configParam(RATIO_PARAM, 1.0f, 20.0f, 1.0f, "Ratio", ":1");
		configParam(ATTACK_PARAM, 1.0f, 100.0f, 10.0f, "Attack", " ms");
		configParam(RELEASE_PARAM, 1.0f, 300.0f, 10.0f, "Release", " ms");
		configParam(KNEE_PARAM, 0.0f, 24.0f, 6.0f, "Knee", " dB");
		configParam(MAKEUP_PARAM, 0.0f, 60.0f, 0.0f, "Make-up gain", " dB");
		configParam(MIX_PARAM, 0.0f, 1.0f, 1.0f, "Mix", "%", 0.0f, 100.0f);
		configParam(LOOKAHEAD_PARAM, 0.0f, 200.0f, 0.0f, "Lookahead", "% of the attack");
		configButton(BYPASS_PARAM, "Bypass");
		settings.infiniteTop = infiniteTop;
	}

	// The start of process: the bypass button and its light, then the knobs
	// into settings and the readouts. The module reads its lookahead, then
	// calls settings.glide().
	void readKnobs(const ProcessArgs &args) {
		if (bypassTrigger.process(params[BYPASS_PARAM].getValue())) {
			bypass = !bypass;
		}
		lights[BYPASS_LIGHT].setBrightness(bypass ? 1.0f : 0.0f);

		settings.update(params[THRESHOLD_PARAM].getValue(), params[RATIO_PARAM].getValue(), params[ATTACK_PARAM].getValue(),
			params[RELEASE_PARAM].getValue(), params[KNEE_PARAM].getValue(), params[MAKEUP_PARAM].getValue(),
			params[MIX_PARAM].getValue(), params[LOOKAHEAD_PARAM].getValue(), args.sampleRate);
		threshold = settings.threshold; ratio = settings.ratio; attackTime = settings.attack; releaseTime = settings.release;
		knee = settings.knee; makeup = settings.makeup; mix = settings.mix;
	}

	json_t *dataToJson() override {
		json_t *rootJ = BidooModule::dataToJson();
		json_object_set_new(rootJ, "bypass", json_boolean(bypass));
		return rootJ;
	}

	void dataFromJson(json_t *rootJ) override {
		BidooModule::dataFromJson(rootJ);
		bypass = json_boolean_value(json_object_get(rootJ, "bypass"));
		bypassAmount = bypass ? 1.0f : 0.0f;
	}
};
