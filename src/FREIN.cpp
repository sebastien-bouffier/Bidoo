#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "dsp/digital.hpp"
#include "SampleRead.hpp"
#include "Svf.hpp"
#include <vector>

using namespace std;

struct FREIN : BidooModule {
	enum ParamIds {
		TRIG_PARAM,
		START_PARAM,
		SPEED_PARAM,
		NUM_PARAMS
	};
	enum InputIds {
		INPUT,
		TRIG_INPUT,
		START_INPUT,
		SPEED_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		OUTPUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		BREAK_LIGHT,
		NUM_LIGHTS = BREAK_LIGHT + 3
	};

	enum State { PLAY, BREAK, STOPPED, START, CATCHUP };

	dsp::SchmittTrigger trigTrigger;
	dsp::SchmittTrigger startTrigger;
	State state = PLAY;
	float speed = 1.0f;
	float speedStep = 0.0f;
	double head = 0.0;      // read position, in samples since the break or start
	long long written = 0;  // samples written since the break or start
	float catchup = 0.0f;   // crossfade from the delayed tape to the live input
	// one tape per channel; the read lags the input by at most half the
	// longest time (3 s), so 1.5 s of tape is enough, plus the slow read's
	// SLOW_BEFORE frames before the head
	std::vector<float> tape[PORT_MAX_CHANNELS];
	int tapeSize = 1;
	// the first tape position channel c recorded since the break or start: 0, or where it arrived (F-1560)
	long long from[PORT_MAX_CHANNELS] = {};
	int lastChannels = 0;
	// Every change of state (a break or a start, even in the middle of one)
	// crossfades over 5 ms from the last output.
	State lastState = PLAY;
	float lastOut[PORT_MAX_CHANNELS] = {};
	float held[PORT_MAX_CHANNELS] = {};
	int xfLeft = 0, xfLen = 1;

	FREIN() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		configButton(TRIG_PARAM, "Break (tape stop)");
		configButton(START_PARAM, "Start (tape spin-up)");
		configParam(SPEED_PARAM, 0.5f, 3.0f, 1.0f, "Stop/start time", " s");
		configInput(INPUT, "Audio (polyphonic)");
		configInput(TRIG_INPUT, "Break trigger");
		configInput(START_INPUT, "Start trigger");
		configInput(SPEED_INPUT, "Time CV (0-10 V: +0-2.5 s)");
		configOutput(OUTPUT, "Audio");
		configBypass(INPUT, OUTPUT);
		sampleread::prepareSlowReads();
		resize(48000.f);
	}

	void resize(float sampleRate) {
		tapeSize = (int)(1.5f * sampleRate) + 8 + sampleread::SLOW_TAPS;
		for (auto &t : tape)
			t.assign(tapeSize, 0.0f);
		state = lastState = PLAY;
		speed = 1.0f;
		xfLeft = 0;
	}

	void onSampleRateChange(const SampleRateChangeEvent &e) override {
		resize(e.sampleRate);
	}

	// The tape (varispeed) read at the current speed, on what channel c recorded since the break or start only
	// (F-1560): before it, silence; past the write head (written, recorded this frame), its newest sample. What the
	// tape held there is an older run's. sampleread's reads: its Good kernel from 0.9x (F-2151), its 64-tap slow
	// kernel under it (F-2021). They need frames recorded ahead of the head, GOOD_AFTER and SLOW_AFTER: nearer the
	// write head (the first samples of a start, at almost no gain) the slow read fades into the Good one, the Good
	// one into 4-point Hermite.
	float read(int c, double pos) const {
		const long long i = (long long)pos;
		const double t = pos - (double)i;
		const float lag = (float)((double)written - pos);
		// 0 up to `after` + 1 frames ahead, 1 from 2 `after` + 1
		auto ahead = [lag](int after) { return std::min(1.f, std::max(0.f, (lag - (float)after - 1.f) / (float)after)); };
		const float good = ahead(sampleread::GOOD_AFTER);
		const float slow = std::min(sampleread::slowWeight(speed), ahead(sampleread::SLOW_AFTER));   // > 0: good is 1
		if (good <= 0.f) {
			const std::vector<float> &tp = tape[c];
			auto at = [&](long long j) { return j < from[c] ? 0.f : tp[std::min(j, written) % tapeSize]; };
			return sampleread::hermite(at(i - 1), at(i), at(i + 1), at(i + 2), (float)t);
		}
		alignas(16) float buf[sampleread::SLOW_TAPS];
		float out;
		if (slow > 0.f) {
			gather(c, i - sampleread::SLOW_BEFORE, buf, sampleread::SLOW_TAPS);
			sampleread::slowDot<1>(buf, t, slow, &out);
			return out;
		}
		gather(c, i - sampleread::GOOD_BEFORE, buf, sampleread::GOOD_TAPS);
		sampleread::goodDot<1>(buf, t, &out);
		if (good < 1.f) {
			const float *q = buf + sampleread::GOOD_BEFORE - 1;
			const float h = sampleread::hermite(q[0], q[1], q[2], q[3], (float)t);
			out = h + (out - h) * good;
		}
		return out;
	}

	// Frames first .. first + n - 1 of channel c as read() sees them, with one modulo.
	void gather(int c, long long first, float *buf, int n) const {
		const std::vector<float> &tp = tape[c];
		const long long lo = std::max(first, from[c]), hi = std::min(first + n - 1, written);
		int j = 0;
		while (j < n && first + j < lo)
			buf[j++] = 0.f;
		if (lo <= hi) {
			const int s = (int)(lo % tapeSize), cnt = (int)(hi - lo + 1);
			const int k1 = std::min(cnt, tapeSize - s);
			std::copy(tp.begin() + s, tp.begin() + s + k1, buf + j);
			std::copy(tp.begin(), tp.begin() + (cnt - k1), buf + j + k1);
			j += cnt;
		}
		if (j < n) {
			const float newest = written >= from[c] ? tp[written % tapeSize] : 0.f;
			while (j < n)
				buf[j++] = newest;
		}
	}

	void process(const ProcessArgs &args) override {
		float time = clamp(params[SPEED_PARAM].getValue() + inputs[SPEED_INPUT].getVoltage() * 0.25f, 0.5f, 3.0f);
		bool restarted = false;
		if (trigTrigger.process(params[TRIG_PARAM].getValue() + inputs[TRIG_INPUT].getVoltage())) {
			restarted = true;
			state = BREAK;
			speed = 1.0f;
			speedStep = 1.0f / (args.sampleRate * time);
			head = 0.0;
			written = 0;
		}
		if (startTrigger.process(params[START_PARAM].getValue() + inputs[START_INPUT].getVoltage()) && state != PLAY && state != CATCHUP) {
			restarted = true;
			state = START;
			speed = 0.0f;
			speedStep = 1.0f / (args.sampleRate * time);
			head = 0.0;
			written = 0;
		}

		int channels = std::max(1, inputs[INPUT].getChannels());
		// a channel that arrives starts from silence: nothing of it on the tape before now, nothing to crossfade from
		for (int c = lastChannels; c < channels; c++) {
			from[c] = written;
			held[c] = lastOut[c] = 0.f;
		}
		lastChannels = channels;
		if (restarted)
			for (int c = 0; c < channels; c++)
				from[c] = 0;
		if (restarted || state != lastState) {
			for (int c = 0; c < channels; c++)
				held[c] = lastOut[c];
			xfLen = std::max(1, (int)(0.005f * args.sampleRate));
			xfLeft = xfLen;
		}
		bool tapeRuns = state == BREAK || state == START || state == CATCHUP;
		if (tapeRuns) {
			int w = (int)(written % tapeSize);
			for (int c = 0; c < channels; c++)
				tape[c][w] = finiteOr0(inputs[INPUT].getVoltage(c));   // a NaN kept off the tape: the slow read spreads it
		}

		// fades in and out over the slowest tenth of the speed
		float gain = std::min(1.0f, speed * 10.0f);
		// back to the live input: an equal-power crossfade (the tape lags it)
		float tapeGain = 1.f, liveGain = 0.f;
		if (state == CATCHUP) {
			tapeGain = std::cos(0.5f * float(M_PI) * catchup);
			liveGain = std::sin(0.5f * float(M_PI) * catchup);
		}
		float xf = xfLeft > 0 ? 1.f - (float)xfLeft / (float)xfLen : 1.f;
		for (int c = 0; c < channels; c++) {
			float out;
			switch (state) {
				case PLAY: out = inputs[INPUT].getVoltage(c); break;
				case STOPPED: out = 0.0f; break;
				case CATCHUP: out = read(c, head) * tapeGain + inputs[INPUT].getVoltage(c) * liveGain; break;
				default: out = read(c, head) * gain; break;
			}
			if (xfLeft > 0)
				out = held[c] + (out - held[c]) * xf;
			lastOut[c] = out;
			outputs[OUTPUT].setVoltage(out, c);
		}
		if (xfLeft > 0)
			xfLeft--;
		lastState = state;
		outputs[OUTPUT].setChannels(channels);

		if (tapeRuns) {
			head += speed;
			written++;
		}
		if (state == BREAK) {
			speed -= speedStep;
			if (speed <= 0.0f) {
				speed = 0.0f;
				state = STOPPED;
			}
		}
		else if (state == START) {
			speed += speedStep;
			if (speed >= 1.0f) {
				// up to speed: the tape now lags the input, crossfade back to it
				speed = 1.0f;
				state = CATCHUP;
				catchup = 0.0f;
			}
		}
		else if (state == CATCHUP) {
			catchup += 1.0f / (0.01f * args.sampleRate);
			if (catchup >= 1.0f)
				state = PLAY;
		}

		bool moving = state == BREAK || state == START || state == CATCHUP;
		lights[BREAK_LIGHT].setBrightness(state == STOPPED ? 1.0f : 0.0f);
		lights[BREAK_LIGHT + 1].setBrightness(state == PLAY ? 1.0f : 0.0f);
		lights[BREAK_LIGHT + 2].setBrightness(moving ? 1.0f : 0.0f);
	}
};

struct FREINWidget : BidooWidget {
	FREINWidget(FREIN *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/FREIN.svg"));

		// No screws, as before. The panel (tools/panels/frein.py): one column down the panel's centre, where it draws the
		// lines from each control to its CV jack and centres every label. The controls keep their old centres: STOP and
		// START are the house round button (momentary, as the CKD6s were) at the old buttons' centres, the CV jacks full
		// jacks at the old tiny ones' centres (they fit: 6 px from the knob, 3.6 px from the IN box). IN and OUT sit in
		// their boxes on rows 1 and 0 (IN was 1.15 px higher, OUT 0.15 px).
		const float w = box.size.x;
		const float kGroupPitch = 79.f;   // from one control and its CV jack to the next (GROUP_PITCH in frein.py)
		const theme::Size kSmallLightSize = {mm2px(2.f), mm2px(2.f)};   // SmallLight
		const theme::Pos stop = theme::specific(theme::jackCol(0, 1, w), 50.f + theme::kCKD6Size.h * 0.5f);   // BUTTON_Y
		const theme::Pos stopCv = theme::sameCol(stop, 90.f + theme::kTinyJackSize.h * 0.5f);              // CV_Y
		const theme::Pos speed = theme::colRow(stop, theme::specificCorner(7.5f, 208, theme::kBlueKnobSize));   // KNOB_Y
		// the state light keeps its old corner, 0.05 px left of the column
		addChild(theme::light<SmallLight<RedGreenBlueLight>>(theme::specificCorner(19.5f, 20, kSmallLightSize), module, FREIN::BREAK_LIGHT));

		for (int i = 0; i < 2; i++) {
			BidooRoundButton *b = theme::param<BidooRoundButton>(stop.down(kGroupPitch * i), module, i == 0 ? FREIN::TRIG_PARAM : FREIN::START_PARAM);
			b->momentary = true;
			addParam(b);
		}
		addInput(theme::input<PJ301MPort>(stopCv, module, FREIN::TRIG_INPUT));
		addInput(theme::input<PJ301MPort>(stopCv.down(kGroupPitch), module, FREIN::START_INPUT));
		addParam(theme::param<BidooBlueKnob>(speed, module, FREIN::SPEED_PARAM));
		addInput(theme::input<PJ301MPort>(stopCv.down(2.f * kGroupPitch), module, FREIN::SPEED_INPUT));
		addInput(theme::input<PJ301MPort>(theme::jackAt(0, 1, 1, w), module, FREIN::INPUT));
		addOutput(theme::output<PJ301MPort>(theme::jackAt(0, 1, 0, w), module, FREIN::OUTPUT));
	}
};

Model *modelFREIN = createModel<FREIN, FREINWidget>("FREIN");
