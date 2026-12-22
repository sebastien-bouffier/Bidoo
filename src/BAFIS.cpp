#include "plugin.hpp"
#include "BidooComponents.hpp"
#include "Svf.hpp"
#include "dep/bidoo-dsp/bidoo/dsp/shaping/TanhPade.h"
#include "dep/bidoo-dsp/bidoo/dsp/core/Trig.h"
#include "dep/bidoo-dsp/bidoo/dsp/oversampling/IirHalfBand.h"
#include <cstring>

// Four bands split at three Linkwitz-Riley crossovers (24 dB/oct), each band
// distorted before or after its filters. The bands are built so they add up
// flat: band 1 is LP(f1) then allpasses at f2 and f3, band 2 HP(f1) LP(f2)
// then an allpass at f3, band 3 HP(f1) HP(f2) LP(f3), band 4 HP(f1) HP(f2)
// HP(f3), every LP / HP a pair of Butterworth stages. A band's resonance
// raises the Q of the second stage at its own edges: at its minimum the bands
// sum flat.

// coefficients of a TPT state-variable stage
struct BafisSvfCoef {
	float g = 0.f, r2g = 1.f, h = 1.f, fourR = 2.828427f;
	void set(float gain, float q) {
		float R = 0.5f / q;
		g = gain;
		r2g = 2.f * R + g;
		h = 1.f / (1.f + 2.f * R * g + g * g);
		fourR = 4.f * R;
	}
};

// one stage's state
struct BafisSvf {
	float m1 = 0.f, m2 = 0.f;
	inline float lp(float x, const BafisSvfCoef &c) {
		float hp = (x - c.r2g * m1 - m2) * c.h;
		float bp = c.g * hp + m1;
		float lo = c.g * bp + m2;
		m1 = c.g * hp + bp;
		m2 = c.g * bp + lo;
		return lo;
	}
	inline float hp(float x, const BafisSvfCoef &c) {
		float hi = (x - c.r2g * m1 - m2) * c.h;
		float bp = c.g * hi + m1;
		float lo = c.g * bp + m2;
		m1 = c.g * hi + bp;
		m2 = c.g * bp + lo;
		return hi;
	}
	// allpass: lp + hp - 2R bp = x - 4R bp
	inline float ap(float x, const BafisSvfCoef &c) {
		float hi = (x - c.r2g * m1 - m2) * c.h;
		float bp = c.g * hi + m1;
		float lo = c.g * bp + m2;
		m1 = c.g * hi + bp;
		m2 = c.g * bp + lo;
		return x - c.fourR * bp;
	}
};

// The distortions, at four times the rate (bidoo-dsp's two polyphase IIR halfband
// stages each way): the harmonics up to 3.5 x Nyquist are filtered out instead of
// folding back (2x was not enough for sin(10 x), F-1065: -17 dB of aliasing). Past
// a drive of about 2, tanh, sin and the hard clip also use first-order antiderivative
// anti-aliasing (ADAA) at that rate, which takes the rest of the folding down
// by another 10-15 dB (blended in between, as ADAA's two-sample average would
// otherwise dull the top of a clean band). The drive knob
// (1 to 10) sets d from 0.1 (near linear) to 10, and each curve is scaled so a
// full-scale input (5 V) still reaches full scale: tanh(d x) / tanh(d),
// sin(d x) / sin(d) up to d = pi / 2, clamp(d x) / min(d, 1).
struct BafisShaper {
	bidoo::dsp::IirShaperOversampler<> over;
	float u0 = 0.f;            // ADAA: the previous (4x) sample
	double F0 = 0.0;           // and its antiderivative (double: F1 - F0 cancels)
	bool primed = true;        // F0 belongs to u0 (the previous sample took the ADAA path)

	// log cosh u = |u| - ln 2 + log1p(t), t = e^-2|u| (2^k times a Taylor e^r), log1p(t) = 2 atanh(t / (2 + t));
	// in double, without MinGW's slow exp / log1p
	static double logCosh(float u) {
		double a = std::fabs((double)u);
		double x = std::max(-2.0 * a, -60.0);
		int k = (int)(x * 1.4426950408889634 - 0.5);
		double r = x - k * 0.6931471805599453;
		double e = 1.0 + r * (1.0 + r * (1.0 / 2 + r * (1.0 / 6 + r * (1.0 / 24 + r * (1.0 / 120 + r * (1.0 / 720 + r * (1.0 / 5040 + r * (1.0 / 40320))))))));
		uint64_t bits = (uint64_t)(k + 1023) << 52;
		double p2;
		std::memcpy(&p2, &bits, 8);
		double t = e * p2;
		double s = t / (2.0 + t), s2 = s * s;
		double l = 2.0 * s * (1.0 + s2 * (1.0 / 3 + s2 * (1.0 / 5 + s2 * (1.0 / 7 + s2 * (1.0 / 9 + s2 * (1.0 / 11 + s2 * (1.0 / 13 + s2 * (1.0 / 15))))))));
		return a - 0.6931471805599453 + l;
	}
	static float clipF(float u) {
		float a = std::fabs(u);
		return a <= 1.f ? 0.5f * u * u : a - 0.5f;
	}
	// std::sin by Trig.h's polynomial (MinGW's sinf is slow), within 1e-9 of it up to |u| = 64
	static float sinPoly(float u) {
		if (!(std::fabs(u) <= 64.f))
			return std::sin(u);
		int n;
		double r = bidoo::dsp::trig_detail::reduce((double)u, n);
		double v = (n & 1) ? bidoo::dsp::trig_detail::cosPoly(r) : bidoo::dsp::trig_detail::sinPoly(r);
		return (float)((n & 2) ? -v : v);
	}

	// -cos u, sin's antiderivative, in double (F1 - F0 cancels)
	static double negCos(float u) {
		if (!(std::fabs(u) <= 64.f))
			return -std::cos((double)u);
		int n;
		double r = bidoo::dsp::trig_detail::reduce((double)u, n);
		// cos(r + n pi / 2): cos r, -sin r, -cos r, sin r
		double v = (n & 1) ? bidoo::dsp::trig_detail::sinPoly(r) : bidoo::dsp::trig_detail::cosPoly(r);
		return ((n + 1) & 2) ? v : -v;
	}

	// the sin fold also takes ADAA since F-1065 (it went up to sin(10 x) at 2x with nothing else, and aliased)
	inline float shape(int type, float u, float w) {
		float plain = type == 0 ? bidoo::dsp::tanhPade(u) : type == 1 ? sinPoly(u) : clamp(u, -1.f, 1.f);
		if (w <= 0.f) {
			primed = false;
			return plain;
		}
		double F1 = type == 0 ? logCosh(u) : type == 1 ? negCos(u) : clipF(u);
		float du = u - u0;
		float adaa;
		if (!primed)
			adaa = plain;
		else if (std::fabs(du) < 2e-3f)
			adaa = type == 0 ? bidoo::dsp::tanhPade(0.5f * (u + u0))
				: type == 1 ? sinPoly(0.5f * (u + u0)) : clamp(0.5f * (u + u0), -1.f, 1.f);
		else if (type != 2)
			adaa = (float)((F1 - F0) / du);
		else
			adaa = ((float)F1 - (float)F0) / du;   // the clip's own float quotient, as before
		u0 = u;
		F0 = F1;
		primed = true;
		return plain + (adaa - plain) * w;
	}

	float process(int type, float d, float norm, float x) {
		// ADAA from d = 1 (fully from d = 2)
		float w = clamp(d - 1.f, 0.f, 1.f);
		return over.process(x, 4, [&](float u) { return shape(type, d * u, w); }) * norm;
	}

	static float driveToD(float drive) {
		return 0.1f + (drive - 1.f) * (9.9f / 9.f);
	}
	static float normFor(int type, float d) {
		if (type == 0)
			return 1.f / std::tanh(d);
		if (type == 1)
			return d < 1.5707963f ? 1.f / std::sin(d) : 1.f;
		return 1.f / std::min(d, 1.f);
	}
};

struct BAFIS : BidooModule {
	enum ParamIds {
		FREQ_PARAM,
		Q_PARAM = FREQ_PARAM + 3,
		GAIN_PARAM = Q_PARAM + 4,
		TYPE_PARAM = GAIN_PARAM + 4,
		PREPOST_PARAM = TYPE_PARAM + 4,
		VOLUME_PARAM = PREPOST_PARAM + 4,
		NUM_PARAMS = VOLUME_PARAM + 4
	};
	enum InputIds {
		IN,
		FREQ_INPUT,
		Q_INPUT = FREQ_INPUT + 3,
		GAIN_INPUT = Q_INPUT + 4,
		TYPE_INPUT = GAIN_INPUT + 4,
		PREPOST_INPUT = TYPE_INPUT + 4,
		VOLUME_INPUT = PREPOST_INPUT + 4,
		NUM_INPUTS = VOLUME_INPUT + 4
	};
	enum OutputIds {
		OUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		NUM_LIGHTS
	};

	static constexpr int CONTROL = 16;
	static constexpr float BUTTERWORTH = 0.70710678f;

	struct Band {
		// the filter stages, in the order of the chain described above
		BafisSvf s[6];
		BafisShaper shaper;
		// what is playing, and what the knobs / CVs ask for
		int type = 0, wantType = 0;
		bool post = false, wantPost = false;
		// a type or pre/post change ducks the band for 2.5 ms, switches, then
		// brings it back in 2.5 ms
		float duck = 1.f;
		float d = 0.1f, norm = 1.f, volume = 0.5f;          // smoothed
		float dTarget = 0.1f, volumeTarget = 0.5f;
		// norm follows the drive's glide by a straight line per control block
		// (its tanh / sin worked out once a block), landing on normFor(d) exactly
		float normEnd = 1.f, normStep = 0.f;
		int normLeft = 0;

		// back to rest: filters and shaper emptied
		void clearState() {
			for (BafisSvf &f : s)
				f = BafisSvf();
			shaper = BafisShaper();
		}
		// norm set at once (a new channel, a type change while ducked)
		void setNorm() {
			norm = normEnd = BafisShaper::normFor(type, d);
			normLeft = 0;
		}
	};

	struct Channel {
		Band band[4];
		// crossover i: Butterworth stage; band b's resonant stages at its lower
		// (hpRes) and upper (lpRes) edges
		BafisSvfCoef bw[3], lpRes[4], hpRes[4];
		SvfGainCache gain[3];
	};

	Channel ch[PORT_MAX_CHANNELS];
	dsp::ClockDivider control;
	int lastChannels = 0;
	KnobGlide xoverGlide[3];

	static float knobToPitch(float v) { return 4.5f + 9.5f * v; }
	static float freqToKnob(float f) { return (std::log2(f) - 4.5f) / 9.5f; }

	BAFIS() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		const float defaults[3] = {200.f, 1000.f, 5000.f};
		for (int i = 0; i < 3; i++) {
			configParam(FREQ_PARAM + i, 0.f, 1.f, freqToKnob(defaults[i]), "Crossover " + std::to_string(i + 1), " Hz", std::pow(2.f, 9.5f), std::pow(2.f, 4.5f));
			configInput(FREQ_INPUT + i, "Crossover " + std::to_string(i + 1) + " CV (1V/oct)");
		}
		for (int i = 0; i < 4; i++) {
			std::string band = "Band " + std::to_string(i + 1) + " ";
			configParam(Q_PARAM + i, .1f, 1.f, .1f, band + "resonance (minimum: the bands add up flat)", "%", 0.f, 100.f);
			configParam(GAIN_PARAM + i, 1.f, 10.f, 1.f, band + "drive (1: clean)", "x");
			configSwitch(TYPE_PARAM + i, 0.f, 2.f, 0.f, band + "distortion", {"tanh", "sin", "digital"});
			configSwitch(PREPOST_PARAM + i, 0.f, 1.f, 0.f, band + "distortion", {"Before the filter", "After the filter"});
			configParam(VOLUME_PARAM + i, 0.f, 1.f, 0.5f, band + "volume", "%", 0.f, 100.f);
			configInput(Q_INPUT + i, band + "resonance CV");
			configInput(GAIN_INPUT + i, band + "drive CV");
			configInput(TYPE_INPUT + i, band + "distortion CV (0-3.3 V tanh, 3.3-6.7 V sin, above digital)");
			configInput(PREPOST_INPUT + i, band + "pre/post CV (1 V and above: after the filter)");
			configInput(VOLUME_INPUT + i, band + "volume CV");
		}
		configInput(IN, "Audio");
		configOutput(OUT, "Audio");
		configBypass(IN, OUT);
		control.setDivision(CONTROL);
	}

	// knobs and CVs, every CONTROL samples (and at once when the channel count changes)
	void readControls(int channels, float sampleRate) {
		// the crossover knobs glide (in pitch): a knob moves in steps, one per frame of the UI
		float xoverPitch[3];
		const float xoverStep = std::min(1.f, knobGlideCoef(sampleRate) * (float)CONTROL);
		for (int i = 0; i < 3; i++)
			xoverPitch[i] = xoverGlide[i].step(knobToPitch(params[FREQ_PARAM + i].getValue()), xoverStep);
		for (int c = 0; c < channels; c++) {
			Channel &k = ch[c];
			// crossovers kept in order
			float g[3];
			float pitch = 0.f;
			for (int i = 0; i < 3; i++) {
				float p = clamp(xoverPitch[i] + inputs[FREQ_INPUT + i].getPolyVoltage(c), 4.5f, 14.f);
				pitch = i == 0 ? p : std::max(pitch, p);
				g[i] = k.gain[i].get(dsp::exp2_taylor5(pitch), sampleRate);
				k.bw[i].set(g[i], BUTTERWORTH);
			}
			for (int b = 0; b < 4; b++) {
				Band &band = k.band[b];
				// resonance: Butterworth at the knob's minimum, up to Q 10
				float r = clamp((params[Q_PARAM + b].getValue() + inputs[Q_INPUT + b].getPolyVoltage(c) * 0.1f - 0.1f) / 0.9f, 0.f, 1.f);
				float q = BUTTERWORTH * std::pow(10.f / BUTTERWORTH, r);
				if (b < 3)
					k.lpRes[b].set(g[b], q);
				if (b > 0)
					k.hpRes[b].set(g[b - 1], q);
				float drive = clamp(params[GAIN_PARAM + b].getValue() + inputs[GAIN_INPUT + b].getPolyVoltage(c), 1.f, 10.0f);
				band.dTarget = BafisShaper::driveToD(drive);
				band.volumeTarget = clamp(params[VOLUME_PARAM + b].getValue() + inputs[VOLUME_INPUT + b].getPolyVoltage(c) * 0.1f, 0.f, 1.0f);
				band.wantType = inputs[TYPE_INPUT + b].isConnected()
					? clamp((int)(inputs[TYPE_INPUT + b].getPolyVoltage(c) * 0.3f), 0, 2)
					: clamp((int)params[TYPE_PARAM + b].getValue(), 0, 2);
				band.wantPost = inputs[PREPOST_INPUT + b].isConnected()
					? inputs[PREPOST_INPUT + b].getPolyVoltage(c) >= 1.f
					: params[PREPOST_PARAM + b].getValue() > 0.5f;
			}
		}
	}

	// the band's filters (s: its stages, see the top)
	static float filterBand(int b, Band &band, const Channel &k, float x) {
		BafisSvf *s = band.s;
		switch (b) {
			case 0:
				x = s[1].lp(s[0].lp(x, k.bw[0]), k.lpRes[0]);
				x = s[2].ap(x, k.bw[1]);
				return s[3].ap(x, k.bw[2]);
			case 1:
				x = s[1].hp(s[0].hp(x, k.bw[0]), k.hpRes[1]);
				x = s[3].lp(s[2].lp(x, k.bw[1]), k.lpRes[1]);
				return s[4].ap(x, k.bw[2]);
			case 2:
				x = s[1].hp(s[0].hp(x, k.bw[0]), k.bw[0]);
				x = s[3].hp(s[2].hp(x, k.bw[1]), k.hpRes[2]);
				return s[5].lp(s[4].lp(x, k.bw[2]), k.lpRes[2]);
			default:
				x = s[1].hp(s[0].hp(x, k.bw[0]), k.bw[0]);
				x = s[3].hp(s[2].hp(x, k.bw[1]), k.bw[1]);
				return s[5].hp(s[4].hp(x, k.bw[2]), k.hpRes[3]);
		}
	}

	void process(const ProcessArgs &args) override {
		if (!outputs[OUT].isConnected())   // nothing listens: skip the 4 oversampled bands
			return;
		int channels = std::max(1, inputs[IN].getChannels());
		const bool tick = control.process();
		if (tick || channels != lastChannels) {
			readControls(channels, args.sampleRate);
			if (channels != lastChannels) {
				// new channels (or ones coming back) start from rest, at what their knobs say
				for (int c = lastChannels; c < channels; c++)
					for (Band &band : ch[c].band) {
						band.type = band.wantType;
						band.post = band.wantPost;
						band.d = band.dTarget;
						band.volume = band.volumeTarget;
						band.duck = 1.f;
						band.setNorm();
						band.clearState();
					}
				lastChannels = channels;
			}
		}
		// 5 ms glides for drive and volume, 2.5 ms ducks for a type or pre/post change
		float smooth = std::min(1.f, 1.f / (0.005f * args.sampleRate));
		float duckStep = 1.f / (0.0025f * args.sampleRate);
		// what is left of a drive glide after one control block
		const float glideLeft = tick ? std::pow(1.f - smooth, (float)CONTROL) : 0.f;

		for (int c = 0; c < channels; c++) {
			Channel &k = ch[c];
			float in = inputs[IN].getVoltage(c) * 0.2f;
			// a NaN or infinity at the input would stay in the filters and the halfbands for good
			if (!std::isfinite(in))
				in = 0.f;
			float out = 0.f;
			for (int b = 0; b < 4; b++) {
				Band &band = k.band[b];
				bool change = band.wantType != band.type || band.wantPost != band.post;
				if (change) {
					band.duck -= duckStep;
					if (band.duck <= 0.f) {
						band.duck = 0.f;
						band.type = band.wantType;
						band.post = band.wantPost;
						band.shaper = BafisShaper();
						band.setNorm();
					}
				}
				else if (band.duck < 1.f)
					band.duck = std::min(1.f, band.duck + duckStep);
				// once a control block: aim norm at the drive the glide reaches by the block's end
				if (tick && (band.d != band.dTarget || band.norm != band.normEnd)) {
					float dEnd = band.dTarget + (band.d - band.dTarget) * glideLeft;
					if (std::fabs(band.dTarget - dEnd) < 1e-4f)
						dEnd = band.dTarget;
					band.normEnd = BafisShaper::normFor(band.type, dEnd);
					band.normStep = (band.normEnd - band.norm) * (1.f / CONTROL);
					band.normLeft = CONTROL;
				}
				if (band.d != band.dTarget) {
					band.d += (band.dTarget - band.d) * smooth;
					if (std::fabs(band.dTarget - band.d) < 1e-4f)
						band.d = band.dTarget;
				}
				if (band.normLeft > 0) {
					band.norm = --band.normLeft > 0 ? band.norm + band.normStep : band.normEnd;
				}
				band.volume += (band.volumeTarget - band.volume) * smooth;

				float x = band.post ? in : band.shaper.process(band.type, band.d, band.norm, in);
				x = filterBand(b, band, k, x);
				if (band.post)
					x = band.shaper.process(band.type, band.d, band.norm, x);
				out += x * band.volume * band.duck;
			}
			// blown up anyway (a NaN from inside): the channel starts again from rest
			if (!std::isfinite(out)) {
				for (Band &band : k.band)
					band.clearState();
				out = 0.f;
			}
			outputs[OUT].setVoltage(bidooSoftLimit(out * 5.0f), c);
		}
		outputs[OUT].setChannels(channels);
	}
};

struct BAFISWidget : BidooWidget {
	BAFISWidget(BAFIS *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/BAFIS.svg"));

		theme::addScrews(this);

		// The panel of tools/panels/bafis.py: the old arrangement, the controls at their old heights (specific: they are
		// the panel's picture of the module), IN and OUT on the grid. Three frequency knobs with their CV jacks over the
		// filter shapes; four columns of Q, gain, type, pre/post and volume, each control with its tiny CV jack kJackGap
		// under it, joined by a line the panel draws. Full jacks don't fit: a small knob, the gap and a PJ301M are 52 px,
		// the rows 46.6 apart. kColRight, kRow, kJackGap and the anchors are the same in tools/panels/bafis.py.
		const float w = box.size.x;
		const float kColRight = 35.f;    // across, between columns and between frequency knobs
		const float kJackGap = 5.f;      // a control's bottom to its jack's top
		const float kRow = 46.6f;        // the columns' rows
		const theme::Size kSmallKnobSize = {mm2px(8.f), mm2px(8.f)};   // BidooSmallBlueKnob
		const theme::Size kCKSSSize = {14.f, 20.64111f};               // CKSS
		// the columns: on their CV jacks' old column (the knobs were 0.31 px right of it), so the four are centred on
		// the panel
		const float qTop = 82.f;
		const theme::Pos qCv = theme::specificCorner(15, qTop + kSmallKnobSize.h + kJackGap, theme::kTinyJackSize);
		const theme::Pos q = theme::colRow(qCv, theme::specificCorner(11, qTop, kSmallKnobSize));
		// the switch centred on its row, as the knobs are
		const theme::Pos prePost = theme::colRow(q, theme::specificCorner(16, qTop + 3 * kRow + (kSmallKnobSize.h - kCKSSSize.h) * 0.5f, kCKSSSize));
		// the frequency knobs and their jacks halfway between the columns (they were 0.24 and 0.5 px left of it): the
		// middle one on the panel's centre
		const theme::Pos freq = theme::colRow(q.right(kColRight * 0.5f), theme::specificCorner(25, 26, theme::kBlueKnobSize));
		const theme::Pos freqCv = theme::colRow(freq, theme::specificCorner(32, 61, theme::kTinyJackSize));
		for (int i = 0; i < 3; i++)
			addParam(theme::param<BidooBlueKnob>(freq.right(kColRight * i), module, BAFIS::FREQ_PARAM + i));
		for (int i = 0; i < 3; i++)
			addInput(theme::input<TinyPJ301MPort>(freqCv.right(kColRight * i), module, BAFIS::FREQ_INPUT + i));
		for (int i = 0; i < 4; i++) {
			const float dx = kColRight * i;
			addParam(theme::param<BidooSmallBlueKnob>(q.right(dx), module, BAFIS::Q_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.right(dx), module, BAFIS::Q_INPUT + i));
			addParam(theme::param<BidooSmallBlueKnob>(q.offset(dx, kRow), module, BAFIS::GAIN_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, kRow), module, BAFIS::GAIN_INPUT + i));
			addParam(theme::param<BidooSmallSnapBlueKnob>(q.offset(dx, 2 * kRow), module, BAFIS::TYPE_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, 2 * kRow), module, BAFIS::TYPE_INPUT + i));
			addParam(theme::param<CKSS>(prePost.right(dx), module, BAFIS::PREPOST_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, 3 * kRow), module, BAFIS::PREPOST_INPUT + i));
			addParam(theme::param<BidooSmallBlueKnob>(q.offset(dx, 4 * kRow), module, BAFIS::VOLUME_PARAM + i));
			addInput(theme::input<TinyPJ301MPort>(qCv.offset(dx, 4 * kRow), module, BAFIS::VOLUME_INPUT + i));
		}

		// IN and OUT: the outer boxes of the bottom row's four columns
		addInput(theme::input<PJ301MPort>(theme::jackAt(0, 4, 0, w), module, BAFIS::IN));
		addOutput(theme::output<PJ301MPort>(theme::jackAt(3, 4, 0, w), module, BAFIS::OUT));
	}
};

Model *modelBAFIS = createModel<BAFIS, BAFISWidget>("BAFIS");
