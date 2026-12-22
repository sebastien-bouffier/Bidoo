// Based on Will Pirkle's courses & Vadim Zavalishin's book

#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "Svf.hpp"
#include "TanPrewarp.hpp"

using simd::float_4;

// Svf (src/Svf.hpp) on four channels at once, one per lane: the same arithmetic in each lane
struct Svf4 {
	float_4 g = 0.f, R = 1.f, h = 1.f;
	float_4 hp = 0.f, bp = 0.f, lp = 0.f, mem1 = 0.f, mem2 = 0.f;

	void set(float_4 gain, float_4 q) {
		g = gain;
		R = 1.0f / (2.0f * q);
		h = 1.0f / (1.0f + 2.0f * R * g + g * g);
	}

	void process(float_4 x) {
		hp = (x - (2.0f * R + g) * mem1 - mem2) * h;
		bp = g * hp + mem1;
		lp = g * bp + mem2;
		mem1 = g * hp + bp;
		mem2 = g * bp + lp;
	}

	// a safety net: a lane whose output is not finite restarts from silence
	void restartNonFinite() {
		const float_4 ok = simd::fabs(lp + bp + hp) <= FLT_MAX;
		if (simd::movemask(ok) == 0xf)
			return;
		hp = simd::ifelse(ok, hp, 0.f);
		bp = simd::ifelse(ok, bp, 0.f);
		lp = simd::ifelse(ok, lp, 0.f);
		mem1 = simd::ifelse(ok, mem1, 0.f);
		mem2 = simd::ifelse(ok, mem2, 0.f);
	}
};

// The cutoff knob: the same law as before (8 Hz at 0, 1 octave per 10%) up to
// 80% (2.1 kHz), then the last 20% reach 21.6 kHz instead of 8.4 kHz (kept
// under 0.45 x the sample rate).
static constexpr float PERCO_KNEE = 0.8f;
static constexpr float PERCO_TOP = 6.369f;  // octaves above C4 at the top: 21.6 kHz

inline float percoKnobPitch(float v) {
	float pitch = v * 10.f - 5.f;
	if (v > PERCO_KNEE)
		pitch += (v - PERCO_KNEE) / (1.f - PERCO_KNEE) * (PERCO_TOP - 5.f);
	return pitch;
}

struct PercoCutoffQuantity : ParamQuantity {
	float getDisplayValue() override {
		return dsp::FREQ_C4 * std::pow(2.f, percoKnobPitch(getValue()));
	}
	void setDisplayValue(float hz) override {
		float pitch = std::log2(std::max(hz, 1.f) / dsp::FREQ_C4);
		float atKnee = percoKnobPitch(PERCO_KNEE);
		float v = pitch <= atKnee ? (pitch + 5.f) / 10.f
			: PERCO_KNEE + (pitch - atKnee) / (PERCO_TOP - atKnee) * (1.f - PERCO_KNEE);
		setValue(clamp(v, 0.f, 1.f));
	}
};

struct PERCO : BidooModule {
	enum ParamIds {
		CUTOFF_PARAM,
		Q_PARAM,
		CMOD_PARAM,
		NUM_PARAMS
	};
	enum InputIds {
		IN,
		CUTOFF_INPUT,
		Q_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		OUT_LP,
		OUT_BP,
		OUT_HP,
		NUM_OUTPUTS
	};
	enum LightIds {
		NUM_LIGHTS
	};

	// four channels per group, one per lane; the gains (a tan each) worked out again only when a cutoff moves
	Svf4 filter[PORT_MAX_CHANNELS / 4];
	SvfGainCacheT<float_4> gain[PORT_MAX_CHANNELS / 4];
	KnobGlide cutoffGlide, qGlide;   // the knobs glide: they move in steps, one per frame of the UI

	PERCO() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		configParam<PercoCutoffQuantity>(CUTOFF_PARAM, 0.f, 1.f, 1.f, "Cutoff", " Hz");
		configParam(Q_PARAM, .1f, 1.f, .1f, "Resonance", "%", 0.f, 100.f);
		configParam(CMOD_PARAM, -1.f, 1.f, 0.f, "Cutoff CV amount", "%", 0.f, 100.f);
		configInput(IN, "Audio (polyphonic)");
		configInput(CUTOFF_INPUT, "Cutoff CV (1V/oct at 100%)");
		configInput(Q_INPUT, "Resonance CV");
		configOutput(OUT_LP, "Low-pass");
		configOutput(OUT_BP, "Band-pass");
		configOutput(OUT_HP, "High-pass");
		configBypass(IN, OUT_LP);
		configBypass(IN, OUT_BP);
		configBypass(IN, OUT_HP);
	}

	void process(const ProcessArgs &args) override {
		// as many channels as the busiest input
		int channels = std::max(1, std::max(inputs[IN].getChannels(), std::max(inputs[CUTOFF_INPUT].getChannels(), inputs[Q_INPUT].getChannels())));
		float freqCvParam = dsp::quadraticBipolar(params[CMOD_PARAM].getValue());
		const float k = knobGlideCoef(args.sampleRate);
		float freqParam = cutoffGlide.step(percoKnobPitch(params[CUTOFF_PARAM].getValue()), k);
		float qParam = qGlide.step(params[Q_PARAM].getValue(), k);

		for (int c0 = 0; c0 < channels; c0 += 4) {
			// lanes past the last channel are worked out too, and not written
			Svf4 &f = filter[c0 / 4];
			const float_4 pitch = freqParam + inputs[CUTOFF_INPUT].getPolyVoltageSimd<float_4>(c0) * freqCvParam;
			// svfGainT keeps it under 0.45 x the sample rate
			const float_4 cutoff = simd::fmax(dsp::FREQ_C4 * dsp::exp2_taylor5(simd::clamp(pitch, -10.f, 10.f)), 1.f);
			const float_4 q = 10.0f * simd::clamp(qParam + inputs[Q_INPUT].getPolyVoltageSimd<float_4>(c0) * 0.2f, 0.1f, 1.0f);
			f.set(gain[c0 / 4].get(cutoff, args.sampleRate), q);
			f.process(finiteOr0(inputs[IN].getPolyVoltageSimd<float_4>(c0)));
			f.restartNonFinite();
			const int lanes = std::min(4, channels - c0);
			for (int j = 0; j < lanes; j++) {
				outputs[OUT_LP].setVoltage(bidooSoftLimit(f.lp[j]), c0 + j);
				outputs[OUT_BP].setVoltage(bidooSoftLimit(f.bp[j]), c0 + j);
				outputs[OUT_HP].setVoltage(bidooSoftLimit(f.hp[j]), c0 + j);
			}
		}
		for (int i = 0; i < NUM_OUTPUTS; i++)
			outputs[i].setChannels(channels);
	}

};

struct PERCOWidget : BidooWidget {
	PERCOWidget(PERCO *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/PERCO.svg"));

		theme::addScrews(this);

		// The panel of tools/panels/perco.py: the old arrangement, the knobs at their old corners (specific: they are the
		// panel's picture of the module), the jacks on the grid. RES is F.MOD mirrored about the cutoff knob.
		const float w = box.size.x;
		// the cutoff knob centred on the panel (its old column, the FREQ jack's, was 0.15 px left)
		const theme::Pos cutoff = theme::sameCol(theme::specific(w * 0.5f, 0), theme::specificCorner(31, 61, theme::kHugeKnobSize).y);
		const theme::Pos cmod = theme::specificCorner(71, 143, theme::kLargeKnobSize);
		const theme::Pos q = cmod.right(-2.f * (cmod.x - cutoff.x));
		addParam(theme::param<BidooHugeBlueKnob>(cutoff, module, PERCO::CUTOFF_PARAM));
		addParam(theme::param<BidooLargeBlueKnob>(q, module, PERCO::Q_PARAM));
		addParam(theme::param<BidooLargeBlueKnob>(cmod, module, PERCO::CMOD_PARAM));

		// the inputs on the second row and the outputs on the bottom row, one grid box each over three columns
		// (the old jacks were 1.15 px higher, the outer ones 3.3 to 3.8 px further out)
		const int inIds[3] = {PERCO::IN, PERCO::CUTOFF_INPUT, PERCO::Q_INPUT};
		const int outIds[3] = {PERCO::OUT_LP, PERCO::OUT_BP, PERCO::OUT_HP};
		for (int i = 0; i < 3; i++) {
			addInput(theme::input<PJ301MPort>(theme::jackAt(i, 3, 1, w), module, inIds[i]));
			addOutput(theme::output<PJ301MPort>(theme::jackAt(i, 3, 0, w), module, outIds[i]));
		}
	}
};

Model *modelPERCO = createModel<PERCO, PERCOWidget>("pErCO");
