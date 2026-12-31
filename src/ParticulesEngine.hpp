// pARtiCuLeS's engine, without Rack: a stereo buffer (the live input, recorded without end, or a file), up to 64 grains
// taken from it (free running or on a clock), each with its own envelope, pitch, direction and pan, then a Fdn16 reverb
// with a shimmer (a pitch shifter in its loop). The module feeds it blocks of kBlock samples.
#pragma once
#include <bidoo/dsp/reverb/FdnReverb.h>
#include <bidoo/dsp/delay/GranularPitchShifter.h>
#include <bidoo/dsp/delay/HistoryTap.h>
#include <bidoo/dsp/synth/StepKernels.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace particules {

constexpr int kBlock = 16;
constexpr int kGrains = 64;
constexpr int kPeaks = 1380;                // the buffer's waveform for the display (finer than the screen up to a 300 % zoom)
constexpr double kLiveSeconds = 20.0;

// Rhythmic divisions of the clock, in beats
struct Division {
	double beats;
	const char *name;
};
inline const Division kDivisions[] = {
	{16.0, "4 bars"}, {8.0, "2 bars"}, {4.0, "1 bar"}, {3.0, "1/2."}, {2.0, "1/2"}, {4.0 / 3.0, "1/2T"}, {1.5, "1/4."},
	{1.0, "1/4"}, {2.0 / 3.0, "1/4T"}, {0.75, "1/8."}, {0.5, "1/8"}, {1.0 / 3.0, "1/8T"}, {0.375, "1/16."}, {0.25, "1/16"},
	{1.0 / 6.0, "1/16T"}, {0.1875, "1/32."}, {0.125, "1/32"}, {1.0 / 12.0, "1/32T"}, {0.0625, "1/64"},
};
constexpr int kNumDivisions = (int)(sizeof(kDivisions) / sizeof(kDivisions[0]));

enum Direction { FORWARD, REVERSE, PINGPONG, RANDOM };
inline const char *const kDirectionNames[] = {"Forward", "Reverse", "Ping-pong", "Random"};
// The shimmer's intervals, upwards, as REI's (Prism): the last two stack two intervals, one on each side
inline const char *const kIntervalNames[] = {"+4TH", "+5TH", "+OCT", "+OCT+5", "+2OCT", "+OCT/+5TH", "+OCT/+2OCT"};
inline const float kIntervalL[] = {5.f, 7.f, 12.f, 19.f, 24.f, 12.f, 12.f};
inline const float kIntervalR[] = {5.f, 7.f, 12.f, 19.f, 24.f, 7.f, 24.f};
constexpr int kNumIntervals = 7;
inline const char *const kDetuneQuantNames[] = {"Free", "Octaves", "Fifths and octaves"};

// The sound the grains read: a ring when it records, the file as it was loaded otherwise. Volts / 5.
struct Buffer {
	std::vector<float> l, r;
	int64_t cap = 0;        // frames it holds
	int64_t length = 0;     // frames that hold sound (up to cap)
	int64_t write = 0;      // where the next recorded frame goes
	double rate = 48000.0;  // the rate it was recorded or loaded at
	float peaks[kPeaks] = {};
	float rms[kPeaks] = {};   // the RMS of each bin, the display's core inside the peaks
	int peakBin = -1;
	double peakSq = 0.0;      // the bin being recorded: its sum of squares and count
	int64_t peakN = 0;
	// the same sound again, with three half-band copies (half, quarter, eighth rate), for the grains' band-limited
	// reads up to 16x (F-1064): what is written to l / r is written here too, sample for sample
	bidoo::dsp::HistoryBuffer hist;

	void allocate(int64_t frames, double sampleRate) {
		cap = std::max<int64_t>(64, frames);
		l.assign((size_t)cap, 0.f);
		r.assign((size_t)cap, 0.f);
		// room for the ring and the reach of a read of its oldest frame, older still (the eighth-rate copy's 64 taps
		// and its half-bands' lag, under 600 frames): a ring of a power of two read garbage there
		hist.prepare((double)(cap + 1024), 1.0, 3);
		length = 0;
		write = 0;
		rate = sampleRate;
		std::fill(peaks, peaks + kPeaks, 0.f);
		std::fill(rms, rms + kPeaks, 0.f);
		peakBin = -1;
	}
	// a file: all of it, from the start
	void fill(const float *fl, const float *fr, int64_t frames, double sampleRate) {
		allocate(frames, sampleRate);
		std::copy(fl, fl + frames, l.begin());
		std::copy(fr, fr + frames, r.begin());
		hist.write(fl, fr, (int)frames);
		length = frames;
		write = frames % cap;
		std::vector<double> sq(kPeaks, 0.0);
		std::vector<int64_t> n(kPeaks, 0);
		for (int64_t i = 0; i < frames; i++) {
			const int b = bin(i);
			peaks[b] = std::max(peaks[b], std::max(std::fabs(fl[i]), std::fabs(fr[i])));
			sq[(size_t)b] += 0.5 * ((double)fl[i] * fl[i] + (double)fr[i] * fr[i]);
			n[(size_t)b]++;
		}
		for (int b = 0; b < kPeaks; b++)
			rms[b] = n[(size_t)b] > 0 ? (float)std::sqrt(sq[(size_t)b] / (double)n[(size_t)b]) : 0.f;
	}
	int64_t oldest() const {
		return length < cap ? 0 : write;
	}
	int bin(int64_t index) const {
		return std::clamp((int)(index * kPeaks / std::max<int64_t>(1, cap)), 0, kPeaks - 1);
	}
	// one recorded frame, mixed over what was there by `g` (the write fades in and out)
	void record(float inL, float inR, float g) {
		float &a = l[(size_t)write], &b = r[(size_t)write];
		a += (inL - a) * g;
		b += (inR - b) * g;
		hist.write(&a, &b, 1);
		const int pb = bin(write);
		if (pb != peakBin) {
			peakBin = pb;
			peaks[pb] = 0.f;
			peakSq = 0.0;
			peakN = 0;
		}
		peaks[pb] = std::max(peaks[pb], std::max(std::fabs(a), std::fabs(b)));
		peakSq += 0.5 * ((double)a * a + (double)b * b);
		rms[pb] = (float)std::sqrt(peakSq / (double)++peakN);
		if (++write >= cap)
			write = 0;
		if (length < cap)
			length++;
	}
	// another buffer's sound, oldest to newest, at a new rate (the grains and the recording then agree on the rate);
	// room for at least the live buffer's length. On the worker (it allocates). bidoo-dsp's band-limited reading:
	// the half-band mips of the sound (MipChain) and a kernel whose stop band starts at the new Nyquist
	// (StepKernels), so nothing folds back when the rate goes down (Hermite did: F-1083)
	void resampleFrom(const Buffer &src, double sampleRate) {
		using namespace bidoo::dsp;
		const double ratio = src.rate / sampleRate;
		const int64_t frames = (int64_t)((double)src.length / ratio);
		const int64_t live = (int64_t)(kLiveSeconds * std::max(48000.0, sampleRate));
		allocate(std::max<int64_t>({(int64_t)((double)src.cap / ratio), live, frames}), sampleRate);
		const int n = (int)src.length;
		if (n <= 0)
			return;
		std::vector<float> xl((size_t)n), xr((size_t)n);
		const int64_t old = src.oldest();
		for (int i = 0; i < n; i++) {
			const size_t j = (size_t)((old + i) % src.cap);
			xl[(size_t)i] = src.l[j];
			xr[(size_t)i] = src.r[j];
		}
		const ResampleKernel &good = ResampleKernel::shared(ResampleQuality::Good);
		MipChain cl, cr;
		cl.build(xl.data(), n, good, StepKernels::kWideTaps);
		cr.build(xr.data(), n, good, StepKernels::kWideTaps);
		// the level where the step is at most 2, then the kernel for that step
		int level = 0;
		double step = ratio;
		while (step > StepKernels::kTop && level + 1 < cl.numLevels()) {
			step *= 0.5;
			level++;
		}
		// up to a rate over 1 / 0.9 of the old one, pitchDown(): the plain kernel left the images of the top of the old
		// band just above its Nyquist, about 12 dB down, for an octave-down grain to play (F-2012)
		const StepKernels &ks = StepKernels::shared();
		const StepKernels::Kernel k = level == 0 && step < StepKernels::kDownBelow
		                                  ? ks.pitchDown()
		                                  : ks.forStep(step, level > 0, StepKernels::levelStop());
		const int taps = k.taps, phases = StepKernels::kPhases;
		const float *dl = cl.data(level), *dr = cr.data(level);
		const int len = cl.length(level);
		const double scale = 1.0 / (double)(1 << level);
		for (int64_t i = 0; i < frames; i++) {
			float a = 0.f, b = 0.f;
			const double pos = (double)i * ratio * scale;
			if (pos >= (double)(-taps / 2) && pos < (double)(len + taps / 2)) {
				const double fl = std::floor(pos);
				const int64_t first = (int64_t)fl - (taps / 2 - 1);
				const double fp = (pos - fl) * phases;
				int p = std::min((int)fp, phases - 1);
				const float frac = (float)(fp - (double)p);
				const float *ka = k.table + (size_t)p * (size_t)taps, *kb = ka + taps;
				float s0, s1;
				resampler_detail::dot2(ka, kb, dl + first, taps, s0, s1);
				a = s0 + (s1 - s0) * frac;
				resampler_detail::dot2(ka, kb, dr + first, taps, s0, s1);
				b = s0 + (s1 - s0) * frac;
			}
			record(a, b, 1.f);
		}
	}
	// The sound at a ring position (wraps), for a head moving `step` frames per sample: band-limited for that speed
	// (HistoryBuffer::readFast on `hist`: a copy at the right rate and a StepKernels kernel, every alias 90 dB down
	// up to 16x). It was a Hermite read, which aliased hard on grains pitched up (F-1064).
	void read(double pos, double step, float &outL, float &outR) const {
		const int64_t written = hist.getWritten();
		if (written <= 0 || cap <= 0) {
			outL = outR = 0.f;
			return;
		}
		// frames back from the newest one, 0..cap: its counter in hist
		double back = (double)((write - 1 + cap) % cap) - pos;
		back -= std::floor(back / (double)cap) * (double)cap;
		hist.readFast((double)(written - 1) - back, step, written - 1, outL, outR);
	}
};

// What the module sets before each block
struct Controls {
	float position = 0.5f;   // 0..1, oldest to newest
	float spray = 0.1f;      // 0..1 of the buffer, around the position
	float scan = 0.f;        // -1..1: the position moves, 1 = at the speed the sound was recorded
	float size = 0.1f;       // seconds, 0.001..2
	bool clockMode = false;
	float rate = 10.f;       // grains a second (free); 0: only TRIG starts them
	float chaos = 0.3f;      // 0 regular .. 1 random (free)
	int division = 13;       // kDivisions index (clock)
	float chance = 1.f;      // probability a division starts grains (clock)
	int count = 1;           // grains started together
	float shape = 0.5f;      // 0 percussive, 0.5 bell, 1 reversed
	float soft = 0.7f;       // 0 sharp .. 1 smooth
	float tune = 0.f;        // semitones
	float detune = 0.f;      // 0..1
	int detuneQuant = 0;     // kDetuneQuantNames
	int direction = FORWARD;
	float width = 0.5f;      // 0..1 random pan
	bool record = true;
	bool freeze = false;     // the reverb's tail held
	float decay = 3.f;       // reverb seconds
	float room = 0.6f;
	float tone = 0.6f;
	float shimmer = 0.f;     // 0..1
	int interval = 2;        // kIntervalNames (+OCT)
	float mix = 0.3f;        // 0 grains .. 1 reverb
	float level = 1.f;
};

struct Grain {
	bool on = false;
	const Buffer *buf = nullptr;
	double pos = 0.0, inc = 1.0;
	int64_t n = 0, len = 1, turn = -1;  // turn: where a ping-pong grain goes back
	float attack = 0.5f, soft = 0.7f;
	float gl = 0.7f, gr = 0.7f;
	int ch = 0;                         // the V/O channel it took (0 when none): its channel in the polyphonic outputs
	int fadeLeft = -1;                  // a grain cut short (its buffer replaced): samples left
	float fadeGain = 1.f;
};

constexpr int kPolyMax = 16;

// The polyphonic outputs: one channel per V/O channel, dry (the grains at MIX 0, times LEVEL, no reverb).
// `channels` is set by the caller (0: off, the engine writes nothing here); the rest is written by process().
struct PolyOut {
	int channels = 0;
	float l[kPolyMax][kBlock] = {}, r[kPolyMax][kBlock] = {}, env[kPolyMax][kBlock] = {};
	bool started[kPolyMax][kBlock] = {};
};

class Engine {
public:
	// the V/O turn counter and the channel of the last grain (read and set by the tests)
	int voctTurn() const { return turnVoct; }
	void setVoctTurn(int t) { turnVoct = t; }
	int lastSpawnChannel() const { return spawnCh; }
	// the buffer the grains read (audio thread), a new one waiting (from the UI) and the old one to free (by the UI)
	std::atomic<Buffer *> pending {nullptr};
	std::atomic<Buffer *> retired {nullptr};
	// for the display: each grain's place (0..1 of the buffer, -1 off) and envelope, the window and the write head
	float grainPos[kGrains] = {};
	float grainEnv[kGrains] = {};
	std::atomic<float> windowLo {0.f}, windowHi {1.f}, scanPos {0.f};
	std::atomic<bool> recording {false};
	std::atomic<int> active {0};
	std::atomic<const Buffer *> view {nullptr};   // the buffer the grains read, for the UI (freed only through `retired`)
	std::atomic<bool> rateMismatch {false};       // REC is on but the buffer is at another rate: the worker resamples it
	std::atomic<int> uiReaders {0};               // UI code holding `view` (ViewLock): the worker frees nothing meanwhile

	// The UI reads `view` through one of these: a retired buffer is not freed while one is alive. The count goes up
	// before `view` is read, and `view` moves off a buffer before it is retired, so a buffer read here can't be freed.
	struct ViewLock {
		Engine &e;
		const Buffer *b;
		explicit ViewLock(Engine &engine) : e(engine) {
			e.uiReaders.fetch_add(1);
			b = e.view.load();
		}
		~ViewLock() {
			e.uiReaders.fetch_sub(1);
		}
	};
	// worker thread only: the old buffer, unless the UI is reading (then at the next call)
	void freeRetired() {
		if (uiReaders.load() == 0)
			delete retired.exchange(nullptr, std::memory_order_acq_rel);
	}

	Engine() {
		std::fill(grainPos, grainPos + kGrains, -1.f);
		buildLut();
	}
	~Engine() {
		delete cur;
		delete draining;
		delete pending.exchange(nullptr);
		delete retired.exchange(nullptr);
	}

	// Before the first block (and on a new rate); allocates
	void prepare(double sampleRate) {
		sr = sampleRate;
		if (!cur) {
			cur = new Buffer;
			cur->allocate((int64_t)(kLiveSeconds * std::max(48000.0, sr)), sr);
		}
		view = cur;
		reverb.prepare(sr);
		for (auto &s : shift)
			s.prepare(sr);
		recGain = 0.f;
		recStep = 1.f / (float)(0.005 * sr);
		fadeLen = std::max(16, (int)(0.003 * sr));
		wetRelease = std::exp(-1.f / (float)(0.3 * sr));
		decayCoef = 1.0 - std::exp(-(double)kBlock / (0.2 * sr));
		gainCoef = 1.f - std::exp(-1.f / (float)(0.02 * sr));
		mixCoef = 1.f - std::exp(-1.f / (float)(0.005 * sr));
		lastPpq = -1.0;
		nextFree = 0.0;
	}

	const Buffer *buffer() const {
		return cur;
	}

	// One block. `ppq`: the clock's beats at each sample (clock mode), `running`: it runs, `bpm` its tempo;
	// `trig`: a grain asked for on that sample; `voct`/`nv`: the V/O channels the grains take in turn.
	// Writes the output (volts / 5), a flag per sample a grain started on, and the newest grain's envelope.
	void process(const float *inL, const float *inR, const double *ppq, bool running, double bpm, const bool *trig,
	             const float *voct, int nv, const Controls &c, float *outL, float *outR, bool *started, float *env, PolyOut *poly = nullptr) {
		takePending();
		// a grain keeps its channel while it lives; when the count drops, the grains above the last channel fold into it
		const int pch = poly ? std::clamp(poly->channels, 0, kPolyMax) : 0;
		const int n = kBlock;
		Buffer &b = *cur;
		recording = c.record;
		// a buffer at another rate (a FLAC file, or Rack's rate changed) is not recorded on until it is resampled
		const bool rateOk = b.rate == sr;
		if (c.record && !rateOk)
			rateMismatch.store(true, std::memory_order_relaxed);
		// what the grains will read: the window, where the scan has got to
		const double seconds = (double)b.length / b.rate;
		if (seconds > 0.0) {
			scan += (double)c.scan * n / sr / seconds;
			scan -= std::floor(scan);
		}
		scanPos = (float)scan;
		const float sizeS = std::clamp(c.size, 0.001f, 2.f);
		// the grains' level: the louder the overlap, the lower (an expected overlap of o grains: 1 / sqrt(o))
		const double perSecond = c.clockMode ? (double)c.count * c.chance * std::max(bpm, 1.0) / 60.0 / kDivisions[clampDiv(c.division)].beats
		                                     : (double)c.count * std::max(c.rate, 1.f);
		const float gainTarget = 1.f / std::sqrt((float)std::max(1.0, perSecond * sizeS));

		float dryL[kBlock], dryR[kBlock];
		for (int i = 0; i < n; i++) {
			// ---- record (fading in and out over 5 ms, so a stop or a start leaves no step in the buffer)
			recGain = std::clamp(recGain + (c.record ? recStep : -recStep), 0.f, 1.f);
			if (recGain > 0.f && b.cap > 0 && rateOk)
				b.record(inL[i], inR[i], recGain);

			// ---- grains asked for: the clock, the free timer, TRIG
			int want = 0;
			if (c.clockMode) {
				const double pos = ppq[i];
				const double div = kDivisions[clampDiv(c.division)].beats;
				if (running && lastPpq >= 0.0 && std::floor(pos / div + 1e-9) != std::floor(lastPpq / div + 1e-9))
					if (rnd() < c.chance)
						want += c.count;
				if (running && lastPpq < 0.0 && std::fabs(pos - std::round(pos / div) * div) < 1e-9 && rnd() < c.chance)
					want += c.count; // the first pulse is a division
				lastPpq = running ? pos : -1.0;
			}
			else {
				lastPpq = -1.0;
				nextFree -= 1.0;
				if (c.rate <= 0.f) {
					nextFree = 0.0; // RATE at 0: only TRIG starts grains (the first comes at once when RATE moves up)
				}
				else if (nextFree <= 0.0) {
					want += c.count;
					const double period = sr / std::clamp((double)c.rate, 0.05, 1000.0);
					const double r = -std::log(std::max(1e-6, (double)rnd()));   // mean 1
					nextFree += period * ((1.0 - c.chaos) + c.chaos * r);
					if (nextFree < 1.0)
						nextFree = 1.0;
				}
			}
			if (trig && trig[i])
				want += c.count;
			started[i] = false;
			if (pch > 0)
				for (int q = 0; q < pch; q++)
					poly->started[q][i] = false;
			for (int k = 0; k < want; k++)
				if (spawn(c, voct, nv, sizeS)) {
					started[i] = true;
					if (pch > 0)
						poly->started[std::min(spawnCh, pch - 1)][i] = true;
				}

			// ---- the grains
			float l = 0.f, r = 0.f;
			float newestEnv = 0.f;
			float pl[kPolyMax], pr[kPolyMax], pe[kPolyMax];
			for (int q = 0; q < pch; q++)
				pl[q] = pr[q] = pe[q] = 0.f;
			for (auto &g : grains) {
				if (!g.on)
					continue;
				const float u = (float)g.n / (float)g.len;
				float e = envelope(u, g.attack, g.soft);
				if (g.fadeLeft >= 0) {
					g.fadeGain = (float)g.fadeLeft / (float)fadeLen;
					e *= g.fadeGain;
					if (--g.fadeLeft < 0)
						g.n = g.len;
				}
				float a, bb;
				g.buf->read(g.pos, g.inc, a, bb);
				l += e * a * g.gl;
				r += e * bb * g.gr;
				newestEnv = e;
				if (pch > 0) {
					const int q = std::min(g.ch, pch - 1);
					pl[q] += e * a * g.gl;
					pr[q] += e * bb * g.gr;
					pe[q] = e;
				}
				g.pos += g.inc;
				if (g.pos >= (double)g.buf->cap)
					g.pos -= (double)g.buf->cap;
				else if (g.pos < 0.0)
					g.pos += (double)g.buf->cap;
				if (++g.n == g.turn)
					g.inc = -g.inc;
				if (g.n >= g.len)
					g.on = false;
			}
			grainGain += gainCoef * (gainTarget - grainGain);
			dryL[i] = l * grainGain;
			dryR[i] = r * grainGain;
			env[i] = newestEnv;
			for (int q = 0; q < pch; q++) {   // LEVEL comes in the last loop, with the mono output's
				poly->l[q][i] = pl[q] * grainGain;
				poly->r[q][i] = pr[q] * grainGain;
				poly->env[q][i] = pe[q];
			}
		}
		retireDraining();

		// ---- reverb, the shimmer in its loop (the last block's wet, pitched, back into it)
		float revL[kBlock], revR[kBlock], wetL[kBlock], wetR[kBlock];
		const int iv = std::clamp(c.interval, 0, kNumIntervals - 1);
		shift[0].setSemitones(kIntervalL[iv]);
		shift[1].setSemitones(kIntervalR[iv]);
		// the loop's gain falls as the decay grows (a long tail already holds more of the past), and what goes
		// back in ducks when the wet gets loud, so the shimmer can't run away
		const float amount = 0.6f * std::clamp(c.shimmer, 0.f, 1.f) * std::sqrt(3.f / std::max(3.f, c.decay));
		for (int i = 0; i < n; i++) {
			float sl = 0.f, sr2 = 0.f;
			const bool pitched = amount > 0.f || shimmerOn;
			if (pitched) {
				sl = shift[0].process(lastWetL[i]);
				sr2 = shift[1].process(lastWetR[i]);
			}
			shimmerNow += (amount - shimmerNow) * 0.002f;
			shimmerOn = shimmerNow > 1e-4f;
			wetEnv = std::max(std::max(std::fabs(lastWetL[i]), std::fabs(lastWetR[i])), wetEnv * wetRelease);
			const float duck = wetEnv > 0.5f ? 0.5f / wetEnv : 1.f;
			if (pitched) {
				revL[i] = dryL[i] + std::tanh(sl * shimmerNow * duck);
				revR[i] = dryR[i] + std::tanh(sr2 * shimmerNow * duck);
			}
			else {   // tanh(0): nothing to add
				revL[i] = dryL[i];
				revR[i] = dryR[i];
			}
		}
		bidoo::dsp::reverb::FdnReverbParams p;
		// DECAY glides (about 200 ms, on a log scale): a jump of the reverb time jumped the tail's level
		const double decayTarget = std::log(std::clamp((double)c.decay, 0.1, 30.0));
		decayLog = decayLog < -50.0 ? decayTarget : decayLog + decayCoef * (decayTarget - decayLog);
		p.rt60 = std::exp(decayLog);
		p.size = c.room;
		p.brightness = c.tone;
		p.width = 1.0;
		p.modulation = 0.5;
		p.freeze = c.freeze;
		reverb.process(revL, revR, wetL, wetR, n, p);
		for (int i = 0; i < n; i++) {
			lastWetL[i] = wetL[i];
			lastWetR[i] = wetR[i];
			mixNow += mixCoef * (c.mix - mixNow);
			levelNow += mixCoef * (c.level - levelNow);
			if (mixNow != mixTrig) {   // the mix law again only while MIX glides
				mixTrig = mixNow;
				mixDry = std::cos(mixNow * 1.5707963f);
				mixWet = std::sin(mixNow * 1.5707963f);
			}
			outL[i] = (dryL[i] * mixDry + wetL[i] * mixWet) * levelNow;
			outR[i] = (dryR[i] * mixDry + wetR[i] * mixWet) * levelNow;
			for (int q = 0; q < pch; q++) {
				poly->l[q][i] *= levelNow;
				poly->r[q][i] *= levelNow;
			}
		}

		// ---- for the display
		int count = 0;
		const int64_t old = b.oldest();
		const double len = (double)std::max<int64_t>(1, b.length);
		for (int k = 0; k < kGrains; k++) {
			const Grain &g = grains[k];
			if (g.on && g.buf == cur) {
				double rel = g.pos - (double)old;
				rel -= std::floor(rel / (double)b.cap) * (double)b.cap;
				grainPos[k] = (float)std::clamp(rel / len, 0.0, 1.0);
				grainEnv[k] = envelope((float)g.n / (float)g.len, g.attack, g.soft) * (g.fadeLeft >= 0 ? g.fadeGain : 1.f);
				count++;
			}
			else {
				grainPos[k] = -1.f;
			}
		}
		active = count;
		const float base = wrap01(c.position + (float)scan);
		windowLo = base - 0.5f * c.spray;
		windowHi = base + 0.5f * c.spray;
	}

	// The envelope at u (0..1 of the grain): rises over `attack` of it, falls over the rest; `soft` blends a straight
	// rise and a sharp fall with raised cosines. Zero at both ends.
	float envelope(float u, float attack, float soft) const {
		if (u <= 0.f || u >= 1.f)
			return 0.f;
		const float x = std::min(1.f, u / attack);
		const float y = std::min(1.f, (1.f - u) / (1.f - attack));
		const float y2 = y * y;
		const float rise = x + (cosine(x) - x) * soft;
		const float fall = y2 * y2 + (cosine(y) - y2 * y2) * soft;
		return rise * fall;
	}

	void seed(uint32_t s) {
		rng = s ? s : 1;
	}

private:
	static int clampDiv(int d) {
		return std::clamp(d, 0, kNumDivisions - 1);
	}
	static float wrap01(float x) {
		return x - std::floor(x);
	}
	float rnd() {
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		return (float)(rng >> 8) * (1.f / 16777216.f);
	}

	// raised cosine 0..1, from a table
	void buildLut() {
		for (int i = 0; i <= kLut; i++)
			lut[i] = 0.5f - 0.5f * std::cos(3.14159265f * (float)i / (float)kLut);
	}
	float cosine(float x) const {
		const float f = x * (float)kLut;
		const int i = std::min(kLut - 1, (int)f);
		return lut[i] + (lut[i + 1] - lut[i]) * (f - (float)i);
	}

	// A new grain: where it reads, how fast and which way, its envelope and pan. False when all 64 play.
	bool spawn(const Controls &c, const float *voct, int nv, float sizeS) {
		Buffer &b = *cur;
		if (b.length < 64)
			return false;
		Grain *g = nullptr;
		for (auto &x : grains)
			if (!x.on) {
				g = &x;
				break;
			}
		if (!g)
			return false;
		// pitch: V/O in turn, TUNE, DETUNE (free or on octaves / fifths)
		// turnVoct stays below kTurnWrap = lcm(1..16): the channel (turnVoct % nv) is the same as with a counter that
		// never wraps, for every count 1..16, also when the count changes while playing
		spawnCh = nv > 0 ? turnVoct % nv : 0;
		float semis = c.tune + (nv > 0 ? 12.f * voct[spawnCh] : 0.f);
		if (nv > 0 && ++turnVoct >= kTurnWrap)
			turnVoct = 0;
		if (c.detune > 0.f) {
			if (c.detuneQuant == 0) {
				semis += (rnd() * 2.f - 1.f) * 12.f * c.detune * c.detune;
			}
			else if (rnd() < c.detune) {
				static const float oct[] = {-12.f, 12.f};
				static const float fifth[] = {-12.f, 7.f, 12.f, 19.f};
				semis += c.detuneQuant == 1 ? oct[(int)(rnd() * 2.f) % 2] : fifth[(int)(rnd() * 4.f) % 4];
			}
		}
		const double ratio = std::pow(2.0, std::clamp(semis, -48.f, 48.f) / 12.0) * b.rate / sr;
		int dir = c.direction == RANDOM ? (int)(rnd() * 3.f) % 3 : std::clamp(c.direction, 0, 2);
		const int64_t len = std::max<int64_t>(16, (int64_t)(sizeS * sr));
		// how far it reads ahead of and behind where it starts, in frames
		const double span = (double)len * ratio;
		const double ahead = dir == FORWARD ? span : dir == PINGPONG ? span * 0.5 : 0.0;
		const double behind = dir == REVERSE ? span : 0.0;
		// where it may start (frames after the oldest): never across the write head, which moves on while it plays
		const double length = (double)b.length, guard = 64.0;
		const bool rec = recGain > 0.f || c.record;
		const bool full = b.length >= b.cap;
		double lo = behind, hi = length - ahead;
		if (rec) {
			hi = length - guard - std::max(0.0, ahead - (dir == PINGPONG ? 0.5 : 1.0) * (double)len);
			if (full)
				lo = behind + (double)len + guard;
		}
		double p = c.position + scan + (rnd() - 0.5f) * c.spray;
		p -= std::floor(p);
		double start = p * length;
		if (lo <= hi)
			start = std::clamp(start, lo, hi);
		else
			start = std::clamp(0.5 * (lo + hi), 0.0, length);
		g->on = true;
		g->buf = cur;
		g->pos = (double)b.oldest() + start;
		if (g->pos >= (double)b.cap)
			g->pos -= (double)b.cap;
		g->inc = dir == REVERSE ? -ratio : ratio;
		g->n = 0;
		g->len = len;
		g->turn = dir == PINGPONG ? len / 2 : -1;
		const float minAttack = std::min(0.5f, (float)(0.0003 * sr) / (float)len);
		g->attack = minAttack + c.shape * (1.f - 2.f * minAttack);
		g->soft = c.soft;
		// equal power, 1 on both sides in the middle
		const float pan = (rnd() * 2.f - 1.f) * std::clamp(c.width, 0.f, 1.f);
		g->gl = 1.41421356f * std::cos((pan + 1.f) * 0.78539816f);
		g->gr = 1.41421356f * std::sin((pan + 1.f) * 0.78539816f);
		g->ch = spawnCh;
		g->fadeLeft = -1;
		g->fadeGain = 1.f;
		return true;
	}

	// A buffer from the UI (a file, a patch): the grains on the old one fade out over 3 ms, then it goes back to be freed
	void takePending() {
		if (draining || !pending.load(std::memory_order_relaxed))
			return;
		Buffer *nb = pending.exchange(nullptr, std::memory_order_acq_rel);
		if (!nb)
			return;
		draining = cur;
		cur = nb;
		view = cur;
		for (auto &g : grains)
			if (g.on && g.buf == draining)
				g.fadeLeft = fadeLen;
		scan = 0.0;
	}
	void retireDraining() {
		if (!draining)
			return;
		for (auto &g : grains)
			if (g.on && g.buf == draining)
				return;
		if (retired.load(std::memory_order_relaxed))
			return; // the UI has not freed the last one yet
		retired.store(draining, std::memory_order_release);
		draining = nullptr;
	}

	static constexpr int kLut = 512;
	float lut[kLut + 1] = {};
	double sr = 48000.0;
	Buffer *cur = nullptr, *draining = nullptr;
	std::array<Grain, kGrains> grains {};
	uint32_t rng = 0x9E3779B9u;
	static constexpr int kTurnWrap = 720720;   // lcm(1..16)
	int turnVoct = 0, spawnCh = 0;
	double scan = 0.0, lastPpq = -1.0, nextFree = 0.0;
	float recGain = 0.f, recStep = 0.001f;
	float grainGain = 1.f, gainCoef = 0.001f;
	int fadeLen = 144;
	bidoo::dsp::reverb::FdnReverb reverb;
	bidoo::dsp::GranularPitchShifter shift[2];
	float lastWetL[kBlock] = {}, lastWetR[kBlock] = {};
	float shimmerNow = 0.f, wetEnv = 0.f, wetRelease = 0.9999f;
	double decayLog = -100.0, decayCoef = 0.01;   // per block
	bool shimmerOn = false;
	float mixNow = 0.3f, levelNow = 1.f, mixCoef = 0.01f;
	float mixTrig = -1.f, mixDry = 1.f, mixWet = 0.f;   // the mix law at mixTrig
};

}  // namespace particules
