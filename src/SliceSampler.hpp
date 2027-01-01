#pragma once
#include <rack.hpp>
#include "plugin.hpp"
#include "BidooComponents.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include "SampleFile.hpp"
#include "dep/waves.hpp"
#include "SampleRead.hpp"
#include "dep/bidoo-dsp/bidoo/dsp/core/Trig.h"

using namespace rack;

// The engine shared by POUPRE, MAGMA and OAI: samples played as 16 polyphonic
// slice voices, with a state-variable filter and choke groups (kill) for MAGMA
// and OAI, and a background loader.

// Linear up to 8 V, then bends to stay under 10 V (9.95 V at most).
inline float sliceSoftLimit(float x) {
	float a = std::fabs(x);
	if (a <= 8.0f)
		return x;
	return std::copysign(8.0f + 1.95f * std::tanh((a - 8.0f) * 0.5f), x);
}

struct SliceSample {
	std::vector<float> data;
	sampleread::Mip<1> mip;  // band-limited copies, for playing faster than 1x
	float sampleRate = 0.f;
	int size() const { return (int)data.size(); }
};

// Samples in slots (POUPRE and MAGMA: 1, OAI: one per voice). The worker loads
// them and puts each in `pending`; the audio thread takes it and moves the old
// one to `retired`, which the worker frees.
struct SliceBank {
	static constexpr int MAX_SLOTS = 16;
	int slots = 1;
	SliceSample *current[MAX_SLOTS] = {};          // audio thread
	std::atomic<SliceSample*> pending[MAX_SLOTS];
	std::atomic<SliceSample*> retired[MAX_SLOTS];

	std::thread worker;
	std::mutex jobMutex;
	std::condition_variable jobCv;
	struct Job { int slot; std::string path; float rate; };
	std::deque<Job> jobs;
	std::string paths[MAX_SLOTS];                  // under jobMutex
	std::atomic<bool> quit{false};
	std::atomic<float> reloadRate{0.f};            // set by the audio thread
	std::atomic<int> busy{0};                      // jobs queued or running

	explicit SliceBank(int n) : slots(n) {
		for (int i = 0; i < MAX_SLOTS; i++) {
			pending[i] = nullptr;
			retired[i] = nullptr;
		}
		worker = std::thread(&SliceBank::workerLoop, this);
	}

	~SliceBank() {
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			quit = true;
		}
		jobCv.notify_all();
		if (worker.joinable())
			worker.join();
		for (int i = 0; i < MAX_SLOTS; i++) {
			delete pending[i].load();
			delete retired[i].load();
			delete current[i];
		}
	}

	static float engineRate() {
		return (APP && APP->engine) ? APP->engine->getSampleRate() : 48000.f;
	}

	// UI thread: load a file into a slot.
	void load(int slot, const std::string &path) {
		if (slot < 0 || slot >= slots)
			return;
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			paths[slot] = path;
			jobs.push_back({slot, path, engineRate()});
			busy++;
		}
		jobCv.notify_all();
	}

	// UI thread: empty a slot (a patch or preset saved with no sample). Queued
	// as a load with no path: the worker hands over an empty sample and frees
	// the old one, as for any load. Nothing to do when no file was asked for.
	void clear(int slot) {
		if (slot < 0 || slot >= slots)
			return;
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			if (paths[slot].empty())
				return;
			paths[slot].clear();
			jobs.push_back({slot, std::string(), engineRate()});
			busy++;
		}
		jobCv.notify_all();
	}

	std::string path(int slot) {
		std::lock_guard<std::mutex> lock(jobMutex);
		return (slot >= 0 && slot < slots) ? paths[slot] : std::string();
	}

	// Audio thread, every few samples (and while bypassed, so the worker
	// never waits on it).
	void poll(float sampleRate) {
		for (int i = 0; i < slots; i++) {
			if (pending[i].load(std::memory_order_relaxed) && !retired[i].load(std::memory_order_acquire)) {
				SliceSample *s = pending[i].exchange(nullptr, std::memory_order_acq_rel);
				if (s) {
					retired[i].store(current[i], std::memory_order_release);
					current[i] = s;
				}
			}
			// The engine rate changed: load the files again at the new rate
			// (an emptied slot has nothing to load).
			if (current[i] && current[i]->size() > 0 && current[i]->sampleRate != sampleRate && busy.load() == 0)
				reloadRate = sampleRate;
		}
	}

	void workerLoop() {
		std::unique_lock<std::mutex> lock(jobMutex);
		while (!quit) {
			// The audio thread cannot notify without locking: poll for its requests.
			if (jobs.empty())
				jobCv.wait_for(lock, std::chrono::milliseconds(50));
			for (int i = 0; i < slots; i++)
				delete retired[i].exchange(nullptr, std::memory_order_acq_rel);
			float rr = reloadRate.exchange(0.f);
			if (rr > 0.f) {
				for (int i = 0; i < slots; i++) {
					if (!paths[i].empty()) {
						jobs.push_back({i, paths[i], rr});
						busy++;
					}
				}
			}
			if (jobs.empty() || quit)
				continue;
			Job job = jobs.front();
			jobs.pop_front();
			lock.unlock();

			SliceSample *s = new SliceSample();
			s->sampleRate = job.rate;
			// no path: a clear, the slot gets an empty sample (silence)
			if (!job.path.empty()) {
				std::string name, ext;
				int ch = 0, sr = 0, cnt = 0;
				std::vector<dsp::Frame<1>> frames = waves::getMonoWav(job.path, job.rate, name, ext, ch, sr, cnt);
				s->data.resize(frames.size());
				for (size_t k = 0; k < frames.size(); k++)
					s->data[k] = frames[k].samples[0];
				s->mip.build(s->data.data(), s->size());
			}
			// Wait until the audio thread has taken the slot's previous sample.
			while (pending[job.slot].load() && !quit)
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			delete pending[job.slot].exchange(s, std::memory_order_acq_rel);

			lock.lock();
			busy--;
		}
	}
};

// Settings of one slice voice, edited on the panel for the selected channel.
struct SliceSettings {
	float start = 0.0f;
	float len = 1.0f;
	bool loop = false;
	float speed = 0.0f;     // octaves
	int gate = 1;           // 1: a trigger plays the slice, 0: plays while the gate is high
	int filterType = 0;     // 0 none, 1 low-pass, 2 band-pass, 3 high-pass
	float q = 0.1f;
	float freq = 1.0f;
	int kill = -1;          // the channel this one chokes, -1 none

	void reset() {
		*this = SliceSettings();
	}

	void randomize() {
		q = random::uniform();
		freq = random::uniform();
		filterType = (int)(random::uniform() * 4.0f) % 4;
		gate = random::uniform() > 0.5f;
		loop = random::uniform() > 0.5f;
		start = random::uniform();
		len = random::uniform();
		speed = random::uniform() * 2.0f - 1.0f;
		kill = (int)(random::uniform() * 17.0f) - 1;
	}

	json_t *toJson() const {
		json_t *j = json_object();
		json_object_set_new(j, "start", json_real(start));
		json_object_set_new(j, "len", json_real(len));
		json_object_set_new(j, "speed", json_real(speed));
		json_object_set_new(j, "loop", json_boolean(loop));
		json_object_set_new(j, "gate", json_integer(gate));
		json_object_set_new(j, "filterType", json_integer(filterType));
		json_object_set_new(j, "q", json_real(q));
		json_object_set_new(j, "freq", json_real(freq));
		json_object_set_new(j, "kill", json_integer(kill));
		return j;
	}

	void fromJson(json_t *j) {
		reset();
		if (!j)
			return;
		if (json_t *v = json_object_get(j, "start")) start = clamp((float)json_number_value(v), 0.f, 1.f);
		if (json_t *v = json_object_get(j, "len")) len = clamp((float)json_number_value(v), 0.f, 1.f);
		if (json_t *v = json_object_get(j, "speed")) speed = clamp((float)json_number_value(v), -4.f, 4.f);
		if (json_t *v = json_object_get(j, "loop")) loop = json_is_true(v);
		if (json_t *v = json_object_get(j, "gate")) gate = json_integer_value(v) ? 1 : 0;
		if (json_t *v = json_object_get(j, "filterType")) filterType = clamp((int)json_integer_value(v), 0, 3);
		if (json_t *v = json_object_get(j, "q")) q = clamp((float)json_number_value(v), 0.1f, 1.f);
		if (json_t *v = json_object_get(j, "freq")) freq = clamp((float)json_number_value(v), 0.f, 1.f);
		if (json_t *v = json_object_get(j, "kill")) kill = clamp((int)json_integer_value(v), -1, 15);
	}
};

// State-variable filter (zero-delay feedback), cutoff kept under Nyquist.
struct SliceFilter {
	float hp = 0.f, bp = 0.f, lp = 0.f, mem1 = 0.f, mem2 = 0.f;
	// The coefficients, computed again only when the cutoff or Q moves.
	float lastFc = -1.f, lastQ = -1.f, g = 0.f, R = 1.f, norm = 1.f;

	// std::tan(float(M_PI) * fc) for fc in [0, 0.5) as sin / cos by Trig.h's polynomials, in double:
	// the same float on every fc in [1e-5, 0.45], without MinGW's slower tanf
	static float tanPi(float fc) {
		double x = (double)(float(M_PI) * fc);
		if (x <= 0.7853981633974483)
			return (float)(bidoo::dsp::trig_detail::sinPoly(x) / bidoo::dsp::trig_detail::cosPoly(x));
		double y = 1.5707963267948966 - x;
		return (float)(bidoo::dsp::trig_detail::cosPoly(y) / bidoo::dsp::trig_detail::sinPoly(y));
	}

	void process(float sample, float freq, float q, float sampleTime) {
		float fc = clamp(freq * sampleTime, 1e-5f, 0.45f);
		if (fc != lastFc || q != lastQ) {
			lastFc = fc;
			lastQ = q;
			g = tanPi(fc);
			R = 1.0f / (2.0f * q);
			norm = 1.0f / (1.0f + 2.0f * R * g + g * g);
		}
		hp = (sample - (2.0f * R + g) * mem1 - mem2) * norm;
		bp = g * hp + mem1;
		lp = g * bp + mem2;
		mem1 = g * hp + bp;
		mem2 = g * bp + lp;
	}

	void reset() {
		hp = bp = lp = mem1 = mem2 = 0.f;
	}
};

// What one voice plays this sample, from its settings and the polyphonic CVs.
struct SliceControls {
	float start = 0.f, len = 1.f, speed = 1.f;
	bool loop = false;
	int gate = 1;
	int filterType = 0;
	float q = 1.f, freq = 1000.f;
};

struct SliceVoice {
	double head = 0.0;     // double: a float loses the pitch far into long samples
	bool active = false;
	float speed = 1.f;     // of the last sample played
	float lastGain = 0.f;  // declick gain of the last sample played
	dsp::SchmittTrigger trigger;
	SliceFilter filter;
	SliceControls ctl;
	sampleread::Declick<1> dc;
	sampleread::View<1> view;   // kept per voice for its speed cache (level and kernel)
};

// Plays voice v on sample s for one sample; returns the output voltage.
// `gateHigh`/`rise` come from the voice's trigger input.
// `killed`: another voice that chokes this one is playing.
// Every start, restart, stop, choke and loop jump is declicked over
// `fadeLen` samples: the old head fades out while the new one fades in, and a
// slice played to its end fades out just before it.
inline float slicePlay(SliceVoice &v, const SliceSample *s, const SliceControls &c, bool rise, bool gateHigh, bool killed, bool hasFilter, float sampleTime, int fadeLen) {
	int size = s ? s->size() : 0;
	if (size < 2) {
		v.active = false;
		v.dc.reset();
		return 0.f;
	}
	sampleread::View<1> &view = v.view;
	view.d = s->data.data();
	view.n = size;
	view.mip = &s->mip;
	float first = clamp(c.start * size, 0.f, size - 2.f);
	float end = std::min((c.start + c.len) * size, size - 1.f);
	if ((!v.active || c.gate == 1) && rise) {
		if (v.active)
			v.dc.tail(v.head, v.speed, v.lastGain, fadeLen);
		else if (!v.dc.tailActive())
			v.filter.reset();
		v.active = true;
		v.head = first;
		v.dc.fadeIn(fadeLen);
	}
	else if (c.gate == 0 && !gateHigh && v.active) {
		v.dc.tail(v.head, v.speed, v.lastGain, fadeLen);
		v.active = false;
	}
	if (killed && v.active) {
		v.dc.tail(v.head, v.speed, v.lastGain, fadeLen);
		v.active = false;
	}
	if (!v.active && !v.dc.tailActive())
		return 0.f;

	float out = 0.f;
	if (v.active) {
		float g = v.dc.nextIn();
		bool loops = c.loop && c.gate == 0;
		if (!loops) {
			// Fades out just before the end of the slice.
			float left = (float)(end - v.head) / c.speed;
			if (left < fadeLen)
				g *= std::max(left, 0.f) / fadeLen;
		}
		float x;
		view.read(v.head, c.speed, &x);
		out = x * g;
		v.lastGain = g;
		v.speed = c.speed;
	}
	v.dc.addTail(view, &out);
	if (v.active) {
		v.head += c.speed;
		if (v.head >= size - 1 || v.head > end) {
			if (c.loop && c.gate == 0) {
				// The old head goes on from the next sample, fading out.
				v.dc.tail(v.head, c.speed, v.lastGain, fadeLen);
				v.head = first;
				v.dc.fadeIn(fadeLen);
			}
			else
				v.active = false;
		}
	}
	if (hasFilter && c.filterType > 0) {
		v.filter.process(out, c.freq, c.q, sampleTime);
		out = (c.filterType == 1) ? v.filter.lp : (c.filterType == 2) ? v.filter.bp : v.filter.hp;
	}
	return sliceSoftLimit(5.0f * out);
}

// The CVs of voice i on top of its settings. M has the shared input ids;
// M::HAS_FILTER adds the filter inputs.
template <class M>
SliceControls sliceControls(M &m, const SliceSettings &st, int i) {
	SliceControls c;
	c.start = clamp(st.start + m.inputs[M::START_INPUT].getPolyVoltage(i) * 0.1f, 0.f, 1.f);
	c.len = clamp(st.len + m.inputs[M::LEN_INPUT].getPolyVoltage(i) * 0.1f, 0.f, 1.f);
	// The playback rate: TUNE (octaves) plus V/O, 1 V an octave.
	c.speed = dsp::exp2_taylor5(clamp(st.speed + m.inputs[M::VOCT_INPUT].getPolyVoltage(i), -4.f, 4.f));
	c.loop = st.loop && (!m.inputs[M::LOOP_INPUT].isConnected() || m.inputs[M::LOOP_INPUT].getPolyVoltage(i) > 0.1f);
	c.gate = m.inputs[M::GATE_INPUT].isConnected() ? (m.inputs[M::GATE_INPUT].getPolyVoltage(i) >= 1.f ? 1 : 0) : st.gate;
	c.filterType = 0;
	c.q = 1.f;
	c.freq = 1000.f;
	if constexpr (M::HAS_FILTER) {
		c.filterType = m.inputs[M::FILTERTYPE_INPUT].isConnected() ? clamp((int)std::round(m.inputs[M::FILTERTYPE_INPUT].getPolyVoltage(i) * 0.3f), 0, 3) : st.filterType;
		c.q = 10.0f * clamp(st.q + m.inputs[M::Q_INPUT].getPolyVoltage(i) * 0.09f, 0.1f, 1.0f);
		// Cutoff: the knob covers 22 Hz to 16 kHz, plus 1V/oct.
		c.freq = dsp::exp2_taylor5(clamp(4.5f + 9.5f * st.freq + m.inputs[M::FREQ_INPUT].getPolyVoltage(i), 3.f, 15.f));
	}
	return c;
}

// Between two full updates: only what an audio-rate CV can move (speed and
// cutoff), and only when its input is patched.
template <class M>
void sliceFastControls(M &m, const SliceSettings &st, int i, SliceControls &c) {
	if (m.inputs[M::VOCT_INPUT].isConnected())
		c.speed = dsp::exp2_taylor5(clamp(st.speed + m.inputs[M::VOCT_INPUT].getPolyVoltage(i), -4.f, 4.f));
	if constexpr (M::HAS_FILTER) {
		if (m.inputs[M::FREQ_INPUT].isConnected())
			c.freq = dsp::exp2_taylor5(clamp(4.5f + 9.5f * st.freq + m.inputs[M::FREQ_INPUT].getPolyVoltage(i), 3.f, 15.f));
	}
}

// The channel voice j chokes, from its setting or the polyphonic kill CV.
template <class M>
int sliceKill(M &m, const SliceSettings &st, int j) {
	if (m.inputs[M::KILL_INPUT].isConnected())
		return clamp((int)std::round(m.inputs[M::KILL_INPUT].getPolyVoltage(j) * 1.6f) - 1, -1, 15);
	return st.kill;
}

// Shared controls (the slice settings of the selected channel).
template <class M>
void sliceConfig(M &m) {
	m.configParam(M::CHANNEL_PARAM, 0.0f, 15.0f, 0.0f, "Edited channel", "", 0.f, 1.f, 1.f);
	m.paramQuantities[M::CHANNEL_PARAM]->snapEnabled = true;
	m.configParam(M::START_PARAM, 0.0f, 1.0f, 0.0f, "Start", "%", 0.f, 100.f);
	m.configParam(M::LEN_PARAM, 0.0f, 1.0f, 1.0f, "Length", "%", 0.f, 100.f);
	m.configSwitch(M::LOOP_PARAM, 0.0f, 1.0f, 0.0f, "Loop (gate mode)", {"Off", "On"});
	m.configSwitch(M::GATE_PARAM, 0.0f, 1.0f, 1.0f, "Mode", {"Gate", "Trigger"});
	m.configParam(M::TUNE_PARAM, -4.0f, 4.0f, 0.0f, "Tune", " semitones", 0.f, 12.f);   // octaves, shown in semitones
	m.configInput(M::TRIG_INPUT, "Trigger / gate (polyphonic)");
	m.configInput(M::GATE_INPUT, "Mode (above 1 V: trigger, below: gate)");
	m.configInput(M::START_INPUT, "Start (10 V = 100%)");
	m.configInput(M::LEN_INPUT, "Length (10 V = 100%)");
	m.configInput(M::LOOP_INPUT, "Loop (high: on)");
	m.configInput(M::VOCT_INPUT, "V/O: 1 V per octave, 0 V plays the sample at its own pitch (added to TUNE, 4 octaves up or down at most; polyphonic)");
	m.configOutput(M::POLY_OUTPUT, "Audio (polyphonic)");
	if constexpr (M::HAS_FILTER) {
		m.configSwitch(M::FILTERTYPE_PARAM, 0.0f, 3.0f, 0.0f, "Filter", {"Off", "Low-pass", "Band-pass", "High-pass"});
		m.configParam(M::FREQ_PARAM, 0.0f, 1.0f, 1.0f, "Cutoff", " Hz", std::pow(2.f, 9.5f), std::pow(2.f, 4.5f));
		m.configParam(M::Q_PARAM, 0.1f, 1.0f, 0.1f, "Resonance", "", 0.f, 10.f);
		m.configParam(M::KILL_PARAM, -1.0f, 15.0f, -1.0f, "Chokes channel (0: none)", "", 0.f, 1.f, 1.f);
		m.paramQuantities[M::KILL_PARAM]->snapEnabled = true;
		m.configInput(M::FILTERTYPE_INPUT, "Filter type (0, 3.3, 6.7, 10 V)");
		m.configInput(M::FREQ_INPUT, "Cutoff (1V/oct)");
		m.configInput(M::Q_INPUT, "Resonance (10 V = 90%)");
		m.configInput(M::KILL_INPUT, "Chokes channel (polyphonic, 0-10 V = none-16)");
	}
}

// The panel shows the selected channel's settings.
template <class M>
void sliceLoadPanel(M &m, const SliceSettings &st) {
	m.params[M::START_PARAM].setValue(st.start);
	m.params[M::LEN_PARAM].setValue(st.len);
	m.params[M::TUNE_PARAM].setValue(st.speed);
	m.params[M::LOOP_PARAM].setValue(st.loop ? 1.0f : 0.0f);
	m.params[M::GATE_PARAM].setValue(st.gate);
	if constexpr (M::HAS_FILTER) {
		m.params[M::FILTERTYPE_PARAM].setValue(st.filterType);
		m.params[M::Q_PARAM].setValue(st.q);
		m.params[M::FREQ_PARAM].setValue(st.freq);
		m.params[M::KILL_PARAM].setValue(st.kill);
	}
}

template <class M>
void sliceSavePanel(M &m, SliceSettings &st) {
	st.start = m.params[M::START_PARAM].getValue();
	st.len = m.params[M::LEN_PARAM].getValue();
	st.speed = m.params[M::TUNE_PARAM].getValue();
	st.loop = m.params[M::LOOP_PARAM].getValue() > 0.5f;
	st.gate = m.params[M::GATE_PARAM].getValue() > 0.5f ? 1 : 0;
	if constexpr (M::HAS_FILTER) {
		st.filterType = clamp((int)std::round(m.params[M::FILTERTYPE_PARAM].getValue()), 0, 3);
		st.q = m.params[M::Q_PARAM].getValue();
		st.freq = m.params[M::FREQ_PARAM].getValue();
		st.kill = clamp((int)std::round(m.params[M::KILL_PARAM].getValue()), -1, 15);
	}
}

// Slice presets: n equal slices from the start of the sample.
inline void slicePreset(SliceSettings *st, int count, int slices) {
	for (int j = 0; j < count; j++) {
		st[j].start = j * (1.0f / slices);
		st[j].len = 1.0f / slices;
		st[j].speed = 0.0f;
		st[j].loop = false;
		st[j].gate = 1;
	}
}

// The control-rate state of a slice module.
struct SliceRun {
	dsp::ClockDivider control;  // panel and CVs that only move slowly
	bool first = true;
	SliceRun() {
		control.setDivision(16);
		sampleread::prepareSlowReads();  // built off the audio thread: the slow reads take them
	}
};

// One sample of the 16 voices. sampleOf(i) is the sample voice i plays.
// Choking: a voice is choked when another voice that is playing (or starts
// now) names it; a voice starting now is not choked by a voice already
// playing, so the newest note wins. Two voices starting on the same sample
// that choke each other: the lower channel plays, the higher one is cut.
template <class M, class SampleOf>
void sliceProcess(M &m, SliceRun &run, const Module::ProcessArgs &args, SampleOf sampleOf) {
	bool full = run.control.process() || run.first;
	run.first = false;
	if (full) {
		// The panel shows the selected channel.
		int sel = clamp((int)m.params[M::CHANNEL_PARAM].getValue(), 0, 15);
		if (sel != m.currentChannel) {
			m.currentChannel = sel;
			sliceLoadPanel(m, m.settings[m.currentChannel]);
		}
		sliceSavePanel(m, m.settings[m.currentChannel]);
	}

	int c = std::max(m.inputs[M::TRIG_INPUT].getChannels(), 1);
	bool rise[16], high[16];
	for (int i = 0; i < c; i++) {
		SliceVoice &v = m.voices[i];
		rise[i] = v.trigger.process(m.inputs[M::TRIG_INPUT].getVoltage(i), 0.1f, 1.f);
		high[i] = v.trigger.isHigh();
		if (full || rise[i])
			v.ctl = sliceControls(m, m.settings[i], i);
		else
			sliceFastControls(m, m.settings[i], i, v.ctl);
	}
	uint32_t killedMask = 0;
	if constexpr (M::HAS_FILTER) {
		for (int j = 0; j < c; j++) {
			if (m.voices[j].active || rise[j]) {
				int k = sliceKill(m, m.settings[j], j);
				if (k >= 0 && k < c && k != j)
					killedMask |= 1u << k;
			}
		}
		for (int j = 0; j < c; j++)
			if (rise[j])
				killedMask &= ~(1u << j);
		// Two voices starting on the same sample that choke each other (either way):
		// the lower channel has priority, the higher one does not start.
		for (int j = 0; j < c; j++) {
			if (!rise[j])
				continue;
			int k = sliceKill(m, m.settings[j], j);
			if (k >= 0 && k < c && k != j && rise[k])
				killedMask |= 1u << std::max(j, k);
		}
	}
	int fadeLen = sampleread::declickLength(args.sampleRate);
	for (int i = 0; i < c; i++) {
		bool killed = (killedMask >> i) & 1u;
		m.outputs[M::POLY_OUTPUT].setVoltage(slicePlay(m.voices[i], sampleOf(i), m.voices[i].ctl, rise[i], high[i], killed, M::HAS_FILTER, args.sampleTime, fadeLen), i);
	}
	for (int i = c; i < 16; i++) {
		m.voices[i].active = false;
		m.voices[i].dc.reset();
	}
	m.outputs[M::POLY_OUTPUT].setChannels(c);
}

// A preset light flash fades in about a quarter of a second; dt is the time
// since its last update.
inline void slicePresetLight(Light &l, float dt) {
	float b = l.getBrightness();
	if (b > 0.f)
		l.setBrightness(b < 1e-3f ? 0.f : b * std::exp(-4.f * dt));
}

// oAï's and maGma's controls, on the panel of tools/panels/oai.py (maGma's, magma.py, is the same with four preset
// buttons, placed in src/MAGMA.cpp). The old arrangement: the knobs and switches keep their old rows (specific, from
// their old corners), the outer knob columns go over the outer CV jacks (0.26 and 0.74 px from the old knobs), the
// middle one on the panel's centre (0.24 px); the jacks in one box each, as on the old panel, their rows between 6 px
// from the panel's sides (four boxes holding full jacks need more than the theme's 10 px margins leave).
template <class M>
void sliceSamplerControls(ModuleWidget *mw, M *module) {
	const float w = mw->box.size.x;
	const int n = 4;   // the CV rows' columns, N in tools/panels/oai.py
	const theme::Size kSmallLightSize = {mm2px(2.f), mm2px(2.f)};   // SmallLight
	const theme::Size kCKSSSize = {14.f, 20.64111f};                // CKSS
	const theme::Pos left = theme::jackAt(0, n, 2, w), middle = theme::specific(w * 0.5f, 0), right = theme::jackAt(n - 1, n, 2, w);

	// under the title: the sample light and the channel knob, on the panel's centre
	mw->addChild(theme::light<SmallLight<RedGreenBlueLight>>(theme::colRow(middle, theme::specificCorner(56.5f, 20, kSmallLightSize)), module, M::SAMPLE_LIGHT));
	mw->addParam(theme::param<BidooBlueSnapKnob>(theme::colRow(middle, theme::specificCorner(45, 35, theme::kBlueKnobSize)), module, M::CHANNEL_PARAM));

	// two rows of three knobs, then KILL under TUNE and RES; the dial ticks around the channel, filter type and kill
	// knobs are on the panel, centred on these places
	const float kKnobRowBelow = 50.f;
	const theme::Pos knobRow = theme::specificCorner(7, 85, theme::kBlueKnobSize);   // START's old corner: the first row
	const theme::Pos start = theme::colRow(left, knobRow), len = theme::colRow(middle, knobRow), speed = theme::colRow(right, knobRow);
	mw->addParam(theme::param<BidooBlueKnob>(start, module, M::START_PARAM));
	mw->addParam(theme::param<BidooBlueKnob>(len, module, M::LEN_PARAM));
	mw->addParam(theme::param<BidooBlueKnob>(speed, module, M::TUNE_PARAM));
	mw->addParam(theme::param<BidooBlueSnapKnob>(start.down(kKnobRowBelow), module, M::FILTERTYPE_PARAM));
	mw->addParam(theme::param<BidooBlueKnob>(len.down(kKnobRowBelow), module, M::FREQ_PARAM));
	mw->addParam(theme::param<BidooBlueKnob>(speed.down(kKnobRowBelow), module, M::Q_PARAM));
	mw->addParam(theme::param<BidooBlueSnapKnob>(speed.down(2.f * kKnobRowBelow), module, M::KILL_PARAM));

	// the loop and gate switches, under START and LEN, at their old row
	const theme::Pos switchRow = theme::specificCorner(53, 190, kCKSSSize);
	mw->addParam(theme::param<CKSS>(theme::colRow(start, switchRow), module, M::LOOP_PARAM));
	mw->addParam(theme::param<CKSS>(theme::colRow(len, switchRow), module, M::GATE_PARAM));

	// the jacks: a box each, the rows between kBoxLeft and kBoxRight (BOX_LEFT, BOX_RIGHT and CV_GAP in
	// tools/panels/oai.py); four on rows 2 and 1, 2 px apart, then trigger, kill and the poly out on row 0, 4 px apart
	const float kBoxLeft = 6.f, kBoxRight = w - 6.f, kCvGap = 2.f;
	auto boxCentre = [&](int i, int count, float gap) {
		const float bw = (kBoxRight - kBoxLeft - (count - 1) * gap) / count;
		return kBoxLeft + 0.5f * bw + i * (bw + gap);
	};
	const int topIds[4] = {M::START_INPUT, M::LEN_INPUT, M::VOCT_INPUT, M::LOOP_INPUT};
	const int midIds[4] = {M::FILTERTYPE_INPUT, M::FREQ_INPUT, M::Q_INPUT, M::GATE_INPUT};
	for (int i = 0; i < n; i++) {
		mw->addInput(theme::input<PJ301MPort>(theme::specific(boxCentre(i, n, kCvGap), theme::row(2)), module, topIds[i]));
		mw->addInput(theme::input<PJ301MPort>(theme::specific(boxCentre(i, n, kCvGap), theme::row(1)), module, midIds[i]));
	}
	mw->addInput(theme::input<PJ301MPort>(theme::specific(boxCentre(0, 3, theme::kBoxGap), theme::row(0)), module, M::TRIG_INPUT));
	mw->addInput(theme::input<PJ301MPort>(theme::specific(boxCentre(1, 3, theme::kBoxGap), theme::row(0)), module, M::KILL_INPUT));
	mw->addOutput(theme::output<PJ301MPort>(theme::specific(boxCentre(2, 3, theme::kBoxGap), theme::row(0)), module, M::POLY_OUTPUT));
}

// POUPRE's and maGma's module: one sample for the 16 channels, their settings and the four preset buttons (8, 16, 32
// and 64 equal slices). M gives the ids (CHANNEL_PARAM, PRESET_PARAM, SAMPLE_LIGHT, PRESET_LIGHT and the others of
// sliceConfig) and HAS_FILTER; its constructor calls configSlices().
template <class M>
struct SlicePresetModule : BidooModule {
	SliceBank bank{1};
	SliceSettings settings[16];
	SliceVoice voices[16];
	int currentChannel = 0;
	dsp::SchmittTrigger presetTriggers[4];
	SliceRun run;
	dsp::ClockDivider slow;  // the sample handoff, lights and preset buttons

	M &self() { return static_cast<M &>(*this); }

	void configSlices() {
		config(M::NUM_PARAMS, M::NUM_INPUTS, M::NUM_OUTPUTS, M::NUM_LIGHTS);
		slow.setDivision(32);
		sliceConfig(self());
		for (int i = 0; i < 4; i++)
			configButton(M::PRESET_PARAM + i, rack::string::f("Preset: %d slices", 8 << i));
	}

	// The menu and a dropped file load slot 0 (SampleFileWidget).
	std::string getPath() { return bank.path(0); }
	void loadFile(const std::string &path) { bank.load(0, path); }

	void process(const ProcessArgs &args) override {
		if (slow.process()) {
			bank.poll(args.sampleRate);
			bool loaded = bank.current[0] && bank.current[0]->size() > 0;
			lights[M::SAMPLE_LIGHT].setBrightness(loaded ? 0.0f : 1.0f);
			lights[M::SAMPLE_LIGHT+1].setBrightness(loaded ? 1.0f : 0.0f);
			lights[M::SAMPLE_LIGHT+2].setBrightness(0.0f);

			float dt = args.sampleTime * slow.getDivision();
			for (int i = 0; i < 4; i++) {
				slicePresetLight(lights[M::PRESET_LIGHT + i], dt);
				if (presetTriggers[i].process(params[M::PRESET_PARAM + i].getValue())) {
					slicePreset(settings, i == 0 ? 8 : 16, 8 << i);
					lights[M::PRESET_LIGHT + i].setBrightness(1.0f);
					sliceLoadPanel(self(), settings[currentChannel]);
				}
			}
		}

		const SliceSample *smp = bank.current[0];
		sliceProcess(self(), run, args, [smp](int) { return smp; });
	}

	// Bypassed: still takes the loaded samples, so the loader never waits.
	void processBypass(const ProcessArgs &args) override {
		bank.poll(args.sampleRate);
		Module::processBypass(args);
	}

	void onRandomize() override {
		for (int i = 0; i < 16; i++)
			settings[i].randomize();
		sliceLoadPanel(self(), settings[currentChannel]);
	}

	void onReset() override {
		for (int i = 0; i < 16; i++)
			settings[i].reset();
		currentChannel = 0;
		sliceLoadPanel(self(), settings[0]);
	}

	json_t *dataToJson() override {
		json_t *rootJ = BidooModule::dataToJson();
		json_object_set_new(rootJ, "lastPath", json_string(bank.path(0).c_str()));
		json_object_set_new(rootJ, "currentChannel", json_integer(currentChannel));
		for (int i = 0; i < 16; i++) {
			json_t *channelJ = settings[i].toJson();
			json_object_set_new(rootJ, ("channel" + std::to_string(i)).c_str(), channelJ);
		}
		return rootJ;
	}

	void dataFromJson(json_t *rootJ) override {
		BidooModule::dataFromJson(rootJ);
		json_t *lastPathJ = json_object_get(rootJ, "lastPath");
		if (json_is_string(lastPathJ) && json_string_value(lastPathJ)[0])
			bank.load(0, json_string_value(lastPathJ));
		else
			bank.clear(0);   // saved with no sample: not the one loaded before
		for (int i = 0; i < 16; i++) {
			json_t *channelJ = json_object_get(rootJ, ("channel" + std::to_string(i)).c_str());
			settings[i].fromJson(channelJ);
		}
		json_t *currentChannelJ = json_object_get(rootJ, "currentChannel");
		currentChannel = currentChannelJ ? clamp((int)json_integer_value(currentChannelJ), 0, 15) : 0;
		params[M::CHANNEL_PARAM].setValue(currentChannel);
		sliceLoadPanel(self(), settings[currentChannel]);
	}
};
