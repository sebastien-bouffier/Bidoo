#include "plugin.hpp"
#include "dsp/digital.hpp"
#include "BidooComponents.hpp"
#include "osdialog.h"
#include "dep/dr_wav/dr_wav.h"
#include "dep/osc/wtOsc.h"
#include "dep/bidoo-dsp/bidoo/dsp/synth/KaiserBlep.h"
#include "dep/lodepng/lodepng.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

using namespace std;

static const char AUDIO_FILTERS[] = "Audio:wav,aif,aiff";
static const char WAV_FILTERS[] = "WAV:wav";
static const char PNG_FILTERS[] = "PNG:png";

// Largest frame size the recorder can hold for a whole table.
static const size_t MAX_FRAME_SIZE = 4 * FS;

// WAV files carry the samples per frame in a "clm " chunk ("<!>2048 ..."),
// as Serum and most wavetable synths read and write it.
static drwav_uint64 readClmChunk(void *user, drwav_read_proc onRead, drwav_seek_proc onSeek, void *readSeekUser, const drwav_chunk_header *header, drwav_container container, const drwav_fmt *fmt) {
	if (memcmp(header->id.fourcc, "clm ", 4) != 0)
		return 0;
	char text[64] = {};
	size_t n = onRead(readSeekUser, text, std::min((size_t)header->sizeInBytes, sizeof(text) - 1));
	int size = 0;
	if (sscanf(text, "<!>%d", &size) == 1 && size > 0)
		*(size_t*)user = size;
	return n;
}

// Mono WAV in memory: channels averaged, cycle set from the "clm " chunk (0 if none).
static bool decodeWav(const std::vector<uint8_t> &bytes, std::vector<float> &mono, size_t &cycle) {
	cycle = 0;
	drwav wav;
	if (bytes.empty() || !drwav_init_memory_ex(&wav, bytes.data(), bytes.size(), readClmChunk, &cycle, 0, NULL))
		return false;
	unsigned channels = std::max(wav.channels, (drwav_uint16)1);
	std::vector<float> data(wav.totalPCMFrameCount * channels);
	size_t frames = drwav_read_pcm_frames_f32(&wav, wav.totalPCMFrameCount, data.data());
	drwav_uninit(&wav);
	mono.resize(frames);
	for (size_t i = 0; i < frames; i++) {
		float sum = 0.f;
		for (unsigned c = 0; c < channels; c++) sum += data[i * channels + c];
		mono[i] = sum / channels;
	}
	return frames > 0;
}

struct WavBuffer {
	std::vector<uint8_t> bytes;
	size_t pos = 0;
};

static size_t wavBufferWrite(void *user, const void *data, size_t size) {
	WavBuffer *b = (WavBuffer*)user;
	if (b->bytes.size() < b->pos + size)
		b->bytes.resize(b->pos + size);
	memcpy(b->bytes.data() + b->pos, data, size);
	b->pos += size;
	return size;
}

static drwav_bool32 wavBufferSeek(void *user, int offset, drwav_seek_origin origin) {
	WavBuffer *b = (WavBuffer*)user;
	long base = origin == DRWAV_SEEK_SET ? 0 : origin == DRWAV_SEEK_CUR ? (long)b->pos : (long)b->bytes.size();
	long pos = base + offset;
	if (pos < 0 || (size_t)pos > b->bytes.size())
		return DRWAV_FALSE;
	b->pos = pos;
	return DRWAV_TRUE;
}

// Mono 32-bit float WAV in memory, `cycle` samples per frame.
static std::vector<uint8_t> encodeWav(const std::vector<float> &samples, int sampleRate, size_t cycle) {
	std::string clm = "<!>" + std::to_string(cycle) + " 00000000 wavetable (Bidoo liMonADe)";
	drwav_metadata meta = {};
	meta.type = drwav_metadata_type_unknown;
	memcpy(meta.data.unknown.id, "clm ", 4);
	meta.data.unknown.chunkLocation = drwav_metadata_location_top_level;
	meta.data.unknown.dataSizeInBytes = clm.size();
	meta.data.unknown.pData = (drwav_uint8*)clm.data();

	drwav_data_format format;
	format.container = drwav_container_riff;
	format.format = DR_WAVE_FORMAT_IEEE_FLOAT;
	format.channels = 1;
	format.sampleRate = sampleRate;
	format.bitsPerSample = 32;
	WavBuffer buffer;
	drwav wav;
	if (!drwav_init_write_with_metadata(&wav, &format, wavBufferWrite, wavBufferSeek, &buffer, NULL, &meta, 1))
		return {};
	size_t written = drwav_write_pcm_frames(&wav, samples.size(), samples.data());
	drwav_uninit(&wav);
	if (written != samples.size())
		return {};
	return buffer.bytes;
}

static std::vector<uint8_t> readBytes(const std::string &path) {
	try {
		return rack::system::readFile(path);
	}
	catch (Exception &e) {
		WARN("liMonADe: cannot read %s: %s", path.c_str(), e.what());
		return {};
	}
}

static bool writeBytes(const std::string &path, const std::vector<uint8_t> &bytes) {
	try {
		rack::system::writeFile(path, bytes);
		return true;
	}
	catch (Exception &e) {
		WARN("liMonADe: cannot write %s: %s", path.c_str(), e.what());
		return false;
	}
}

// Reads a WAV or AIFF file, channels averaged to mono. Empty on failure.
// `cycle` is the frame size the file states, 0 if it states none.
static std::vector<float> readMonoAudio(const std::string &path, size_t &cycle) {
	std::vector<float> mono;
	cycle = 0;
	std::string ext = rack::string::lowercase(rack::system::getExtension(path));
	if (ext == ".wav") {
		if (!decodeWav(readBytes(path), mono, cycle)) {
			WARN("liMonADe: cannot read %s", path.c_str());
			mono.clear();
		}
	}
	else if (ext == ".aif" || ext == ".aiff") {
		unsigned channels = 0, rate = 0;
		drwav_uint64 frames = 0;
		float *data = drwav_open_file_and_read_pcm_frames_f32(path.c_str(), &channels, &rate, &frames, NULL);
		if (!data || channels == 0) {
			WARN("liMonADe: cannot read %s", path.c_str());
			drwav_free(data, NULL);
			return mono;
		}
		mono.resize(frames);
		for (drwav_uint64 i = 0; i < frames; i++) {
			float sum = 0.f;
			for (unsigned c = 0; c < channels; c++) sum += data[i * channels + c];
			mono[i] = sum / channels;
		}
		drwav_free(data, NULL);
	}
	else {
		WARN("liMonADe: unsupported file %s", path.c_str());
	}
	return mono;
}

// One frame per image row, bottom row first, luminance mapped to -1..1.
static bool readPng(const std::string &path, std::vector<float> &samples, unsigned &width) {
	std::vector<unsigned char> image;
	unsigned height = 0;
	std::vector<uint8_t> bytes = readBytes(path);
	unsigned error = bytes.empty() ? 78 : lodepng::decode(image, width, height, bytes, LCT_RGB);
	if (error) {
		WARN("liMonADe: cannot read %s: %s", path.c_str(), lodepng_error_text(error));
		return false;
	}
	samples.resize((size_t)width * height);
	for (size_t i = 0; i < height; i++) {
		const unsigned char *row = image.data() + 3 * (height - i - 1) * width;
		for (size_t j = 0; j < width; j++) {
			float lum = (0.299f * row[3 * j] + 0.587f * row[3 * j + 1] + 0.114f * row[3 * j + 2]) / 255.f;
			samples[i * width + j] = 2.f * lum - 1.f;
		}
	}
	return true;
}

// Writers take a copy of the frames, FS samples each, so that no lock is held during disk access.
static void writeWav(const std::vector<float> &samples, int sampleRate, const std::string &path) {
	std::vector<uint8_t> bytes = encodeWav(samples, sampleRate, FS);
	if (bytes.empty())
		WARN("liMonADe: cannot encode %s", path.c_str());
	else
		writeBytes(path, bytes);
}

// Inverse of readPng, 8 bits per sample.
static void writePng(const std::vector<float> &samples, const std::string &path) {
	size_t height = samples.size() / FS;
	std::vector<unsigned char> image(FS * height * 4);
	for (size_t i = 0; i < height; i++) {
		const float *frame = samples.data() + i * FS;
		unsigned char *row = image.data() + 4 * (height - i - 1) * FS;
		for (size_t j = 0; j < FS; j++) {
			unsigned char v = (unsigned char)(clamp(frame[j] * 0.5f + 0.5f, 0.f, 1.f) * 255.f + 0.5f);
			row[4 * j] = row[4 * j + 1] = row[4 * j + 2] = v;
			row[4 * j + 3] = 255;
		}
	}
	std::vector<unsigned char> bytes;
	unsigned error = lodepng::encode(bytes, image, FS, height);
	if (error)
		WARN("liMonADe: cannot write %s: %s", path.c_str(), lodepng_error_text(error));
	else
		writeBytes(path, bytes);
}

// BEGIN LimonadeHQ (tools: the F-1080 check extracts this block)
// "High-quality anti-aliasing" (right-click menu, on by default; a saved patch keeps its choice).
// - The mipmap level: the lowest whose top harmonic is under Nyquist, crossfaded into the next one over the whole
//   octave at a constant treble power. The default keeps the level whole over the lower half of the octave and fades over the upper half, so
//   the band from about sr/4 up comes and goes once an octave: the brightness breathes during a sweep.
// - Sync: bidoo-dsp's Kaiser BLEP / BLAMP. Soft sync reverses the phase: a change of slope, which the default
//   leaves uncorrected (aliased in the treble); here the reversal lands between samples and gets a BLAMP. Hard sync
//   gets the BLEP of its jump and the BLAMP of its change of slope.
// The output comes kKaiserBlepHalf (12) samples late.
struct LimonadeHQ {
	typedef wtOscillator<float_4> Osc;
	typedef bidoo::dsp::KaiserBlepCorrectorLanes<4> Blep;

	// lv = log2(f * FS / sampleRate): level k0 + 1 is the lowest with no harmonic over Nyquist
	static void levels(float_4 lv, float_4 &level, float_4 &w) {
		float_4 k0 = simd::floor(lv);
		level = simd::clamp(k0 + 1.f, 0.f, (float)(WT_LEVELS - 1));
		// the next level drops the top octave of harmonics; their weight 1 - w = sqrt(2 - 2^frac) keeps the power
		// above sr / 8 steady on a 1 / n spectrum (a saw's): the octave from sr / 8 up loses what the octave at the
		// top gains as it rises
		const float_4 x = dsp::exp2_taylor5(lv - k0);
		w = 1.f - simd::sqrt(simd::fmax(2.f - x, 0.f));
		w = simd::ifelse(k0 + 1.f < 0.f, float_4(0.f), w);
	}

	static float_4 wrap(float_4 x) {
		return x - simd::floor(x);
	}

	// the wave's change over one sample of travel dp (signed) centred on phase p
	static float_4 slope(const wtPlayTable *t, float_4 p, float_4 dp, float_4 pos, float_4 level, float_4 w, int lanes) {
		return Osc::readMip(t, wrap(p + 0.5f * dp), pos, level, w, lanes) - Osc::readMip(t, wrap(p - 0.5f * dp), pos, level, w, lanes);
	}

	// One sample of o (phase and sync state, as wtOscillator::process), its corrections into blep (lane = SIMD lane;
	// blep.advance() done here). Returns the naive wave: push it (with anything else) into blep, then pull.
	static float_4 process(Osc &o, Blep &blep, const wtPlayTable *t, float deltaTime, float_4 freq, float_4 pos, float_4 level, float_4 w, float_4 syncValue, int lanes) {
		blep.advance();
		float_4 dp = simd::clamp(freq * deltaTime, 1e-6f, 0.35f);
		if (o.soft)
			dp *= o.syncDirection;
		else
			o.syncDirection = 1.f;
		const float_4 before = o.phase;
		o.phase = wrap(o.phase + dp);

		if (o.syncEnabled) {
			float_4 deltaSync = syncValue - o.lastSyncValue;
			float_4 syncCrossing = -o.lastSyncValue / deltaSync;
			o.lastSyncValue = syncValue;
			float_4 sync = (0.f < syncCrossing) & (syncCrossing <= 1.f) & (syncValue >= 0.f);
			int syncMask = simd::movemask(sync) & ((1 << lanes) - 1);
			if (syncMask) {
				syncCrossing = simd::ifelse(sync, syncCrossing, float_4(1.f));
				// where the crossing came, in phase, and the slope there (per sample, in the direction of travel)
				const float_4 pc = wrap(before + syncCrossing * dp);
				const float_4 rest = 1.f - syncCrossing;
				const float_4 sBefore = slope(t, pc, dp, pos, level, w, lanes);
				if (o.soft) {
					o.syncDirection = simd::ifelse(sync, -o.syncDirection, o.syncDirection);
					o.phase = simd::ifelse(sync, wrap(pc - rest * dp), o.phase);
					for (int i = 0; i < lanes; i++)
						if (syncMask & (1 << i))
							blep.ramp(i, -2.f * sBefore[i], rest[i]);
				}
				else {
					const float_4 jump = Osc::readMip(t, float_4(0.f), pos, level, w, lanes) - Osc::readMip(t, pc, pos, level, w, lanes);
					const float_4 sAfter = slope(t, float_4(0.f), dp, pos, level, w, lanes);
					for (int i = 0; i < lanes; i++) {
						if (syncMask & (1 << i)) {
							blep.step(i, jump[i], rest[i]);
							blep.ramp(i, sAfter[i] - sBefore[i], rest[i]);
						}
					}
					o.phase = simd::ifelse(sync, rest * dp, o.phase);
				}
			}
		}
		return Osc::readMip(t, o.phase, pos, level, w, lanes);
	}
};
// END LimonadeHQ

struct LIMONADE : BidooModule {
	enum ParamIds {
		RESET_PARAM,
		SYNC_PARAM,
		FREQ_PARAM,
		FINE_PARAM,
		FM_PARAM,
		INDEX_PARAM,
		WTINDEX_PARAM,
		WTINDEXATT_PARAM,
		UNISSON_PARAM,
		UNISSONRANGE_PARAM,
		RECWT_PARAM,
		RECFRAME_PARAM,
		DISPLAYMODE_PARAM,
		LOADSAMPLE_PARAM,
		LOADFRAME_PARAM,
		LOADPNG_PARAM,
		MORPHWT_PARAM,
		MORPHSPECTRUM_PARAM,
		MORPHSPECTRUMCONSTANTPHASE_PARAM,
		REMOVEMORPH_PARAM,
		NORMALIZEWT_PARAM,
		NORMALIZEFRAME_PARAM,
		NORMALIZEALLFRAMES_PARAM,
		REMOVEDC_PARAM,
		WINDOWWT_PARAM,
		WINDOWFRAME_PARAM,
		SMOOTHWT_PARAM,
		SMOOTHFRAME_PARAM,
		ADDFRAME_PARAM,
		REMOVEFRAME_PARAM,
		DISPLAYEDITEDFRAME_PARAM,
		DISPLAYPLAYEDFRAME_PARAM,
		NUM_PARAMS
	};
	enum InputIds {
		PITCH_INPUT,
		FM_INPUT,
		SYNC_INPUT,
		SYNCMODE_INPUT,
		WTINDEX_INPUT,
		IN,
		UNISSONRANGE_INPUT,
		NUM_INPUTS
	};
	enum OutputIds {
		OUT,
		NUM_OUTPUTS
	};
	enum LightIds {
		RECWT_LIGHT,
		RECFRAME_LIGHT,
		NUM_LIGHTS
	};

	// Table edits requested by the audio thread, run by the worker.
	enum Op : uint32_t {
		OP_MORPH_WT = 1 << 0,
		OP_MORPH_SPECTRUM = 1 << 1,
		OP_MORPH_SPECTRUM_CONSTANT_PHASE = 1 << 2,
		OP_REMOVE_MORPH = 1 << 3,
		OP_NORMALIZE_WT = 1 << 4,
		OP_NORMALIZE_FRAME = 1 << 5,
		OP_NORMALIZE_ALL_FRAMES = 1 << 6,
		OP_REMOVE_DC = 1 << 7,
		OP_WINDOW_WT = 1 << 8,
		OP_WINDOW_FRAME = 1 << 9,
		OP_SMOOTH_WT = 1 << 10,
		OP_SMOOTH_FRAME = 1 << 11,
		OP_ADD_FRAME = 1 << 12,
		OP_REMOVE_FRAME = 1 << 13,
		OP_REC_WT = 1 << 14,
		OP_REC_FRAME = 1 << 15,
	};

	static const int MAX_VOICES = 3;
	static const int MAX_GROUPS = (16 * MAX_VOICES + 3) / 4;

	// Editable table: UI and worker threads only, always under tableMutex.
	std::mutex tableMutex;
	wtTable table;
	int morphType = -1;

	// UI thread
	std::string lastPath;
	std::atomic<bool> dirty{true};
	std::atomic<size_t> frameSize{FS};
	int displayMode = 0;
	int displayEditedFrame = 1;
	int displayPlayedFrame = 1;
	// Played position of channel 1, for the displays.
	std::atomic<float> playedPos{0.f};

	// Worker thread: runs edits and builds the band-limited play table.
	std::thread worker;
	std::mutex jobMutex;
	std::condition_variable jobCv;
	std::deque<std::function<void(wtTable&)>> jobs;
	std::atomic<bool> quit{false};
	std::atomic<bool> rebuildRequested{false};
	std::atomic<uint32_t> pendingOps{0};

	// Play table handoff: the worker puts a new table in `pending`; the audio
	// thread takes it and moves its old one to `retired`, which the worker frees.
	std::atomic<wtPlayTable*> pending{nullptr};
	std::atomic<wtPlayTable*> retired{nullptr};
	wtPlayTable *current = nullptr;
	// the table before the last one taken, faded out over 10 ms, then retired
	wtPlayTable *previous = nullptr;
	float previousGain = 0.f;
	// bumped on each new play table: the displays copy from the editable table
	// only when it, or the frame they show, changes
	std::atomic<uint32_t> tableVersion{0};
	std::atomic<size_t> tableFrames{0};

	// Recording: the audio thread fills iRec, then hands it to the worker.
	std::vector<float> iRec;
	size_t recIndex = 0;
	size_t recTarget = 0;
	size_t recCount = 0;
	size_t recFrameSize = FS;
	bool recWt = false;
	bool recFrame = false;
	std::atomic<bool> recBusy{false};

	dsp::SchmittTrigger recWtTrigger, recFrameTrigger, displayModeTrigger, morphWtTrigger, morphSpectrumTrigger, morphSpectrumPhaseConstantTrigger,
	removeMorphingTrigger, normalizeWtTrigger, normalizeFrameTrigger, normalizeAllFramesTrigger, removeDCTrigger, windowWtTrigger, windowFrameTrigger, smoothWtTrigger, smoothFrameTrigger,
	addFrameTrigger, removeFrameTrigger, displayEditedFrameTrigger, displayPlayedFrameTrigger;
	// the panel buttons are read every 16 samples: a press lasts far longer
	dsp::ClockDivider buttonDivider;

	// Audio thread: (channel, unison voice) pairs packed 4 per oscillator.
	wtOscillator<float_4> oscillators[MAX_GROUPS];
	int lastChannels = 0;
	int lastVoices = 0;
	// Channel and unison voice of each lane, rebuilt when either count changes.
	int laneChannel[MAX_GROUPS * 4];
	int laneVoice[MAX_GROUPS * 4];
	float levelBase = 0.f;
	float levelSampleRate = 0.f;
	// right-click "High-quality anti-aliasing" (LimonadeHQ), saved as "hqAntiAliasing"; on when the key is missing
	std::atomic<bool> hqAntiAliasing{true};
	bool hqRunning = false;
	LimonadeHQ::Blep hqBlep[MAX_GROUPS];

	LIMONADE() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		configParam(INDEX_PARAM, 0.0f, 1.0f, 0.0f ,"Edited frame");
		configParam(UNISSON_PARAM, 1.0f, 3.0f, 1.0f, "Voices number")->snapEnabled = true;
		configParam(UNISSONRANGE_PARAM, 0.0f, .02f, 0.0f, "Voices range");

		configSwitch(SYNC_PARAM, 0.f, 1.f, 1.f, "Sync mode", {"Soft", "Hard"});
		configParam(FREQ_PARAM, -54.f, 54.f, 0.f, "Frequency", " Hz", dsp::FREQ_SEMITONE, dsp::FREQ_C4);
		configParam(FINE_PARAM, -1.f, 1.f, 0.f, "Fine frequency");
		configParam(FM_PARAM, 0.f, 1.f, 0.f, "Frequency modulation", "%", 0.f, 100.f);
		configInput(PITCH_INPUT, "V/O (1 V per octave, added to FREQ)");
		configInput(FM_INPUT, "Frequency modulation");
		configInput(SYNC_INPUT, "Sync");
		configInput(SYNCMODE_INPUT, "Sync mode (above 0 V: hard)");
		configInput(WTINDEX_INPUT, "Played frame");
		configInput(UNISSONRANGE_INPUT, "Voices range");
		configInput(IN, "Record");
		configOutput(OUT, "Audio");

		configParam(WTINDEX_PARAM, 0.0f, 1.0f, 0.0f, "Played frame");
		configParam(WTINDEXATT_PARAM, -1.0f, 1.0f, 1.0f, "Played frame attenuation");
		configButton(RECWT_PARAM, "Rec. wavetable");
		configButton(RECFRAME_PARAM, "Rec. frame");
		configButton(DISPLAYMODE_PARAM, "3D Wavetable display");
		configButton(DISPLAYEDITEDFRAME_PARAM, "Edited frame display");
		configButton(DISPLAYPLAYEDFRAME_PARAM, "Played frame display");
		configButton(LOADSAMPLE_PARAM, "Load wavetable");
		configButton(LOADFRAME_PARAM, "Load frame");
		configButton(LOADPNG_PARAM, "Load png");
		configButton(MORPHWT_PARAM, "Morph wavetable");
		configButton(MORPHSPECTRUM_PARAM, "Morph spectrum amplitude and phase");
		configButton(MORPHSPECTRUMCONSTANTPHASE_PARAM, "Morph spectrum amplitude constant phase");
		configButton(REMOVEMORPH_PARAM, "Remove morphing");
		configButton(NORMALIZEWT_PARAM, "Normalize wavetable");
		configButton(NORMALIZEFRAME_PARAM, "Normalize frame");
		configButton(NORMALIZEALLFRAMES_PARAM, "Normalize all frames");
		configButton(REMOVEDC_PARAM, "Remove DC offset");
		configButton(WINDOWWT_PARAM, "Fade wavetable frame edges");
		configButton(WINDOWFRAME_PARAM, "Fade frame edges");
		configButton(SMOOTHWT_PARAM, "Smooth wavetable loop points");
		configButton(SMOOTHFRAME_PARAM, "Smooth frame loop point");
		configButton(ADDFRAME_PARAM, "Add frame");
		configButton(REMOVEFRAME_PARAM, "Remove frame");

		buttonDivider.setDivision(16);
		iRec.resize(MAX_FRAME_SIZE * NF);
		worker = std::thread(&LIMONADE::workerLoop, this);
	}

	~LIMONADE() {
		quit = true;
		jobCv.notify_one();
		if (worker.joinable())
			worker.join();
		delete current;
		delete previous;
		delete pending.load();
		delete retired.load();
	}

	void process(const ProcessArgs &args) override;

	// Runs f on the editable table on the worker thread, then rebuilds the play table.
	void postJob(std::function<void(wtTable&)> f) {
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			jobs.push_back(std::move(f));
		}
		jobCv.notify_one();
	}

	void requestRebuild() {
		rebuildRequested = true;
		jobCv.notify_one();
	}

	void workerLoop() {
		while (!quit) {
			std::deque<std::function<void(wtTable&)>> todo;
			{
				std::unique_lock<std::mutex> lock(jobMutex);
				// The audio thread cannot notify without locking, so also poll for its
				// ops (buttons, recordings): 20 ms is quicker than a click is felt.
				jobCv.wait_for(lock, std::chrono::milliseconds(20), [&]{ return quit || !jobs.empty() || rebuildRequested; });
				todo.swap(jobs);
			}
			if (quit)
				break;
			uint32_t ops = pendingOps.exchange(0);
			bool changed = rebuildRequested.exchange(false);
			if (ops || !todo.empty()) {
				std::lock_guard<std::mutex> lock(tableMutex);
				for (auto &job : todo) job(table);
				if (ops) runOps(ops);
				changed = true;
			}
			if (changed)
				publish();
			delete retired.exchange(nullptr);
		}
	}

	void publish() {
		std::vector<float> samples;
		size_t n;
		{
			std::lock_guard<std::mutex> lock(tableMutex);
			n = table.nFrames;
			samples.resize(n * FS);
			for (size_t i = 0; i < n; i++)
				std::copy(table.frames[i].sample.begin(), table.frames[i].sample.end(), samples.begin() + i * FS);
		}
		wtPlayTable *t = new wtPlayTable();
		t->build(samples.data(), n);
		delete pending.exchange(t);
		tableFrames = n;
		tableVersion++;
	}

	// Worker thread, under tableMutex.
	void runOps(uint32_t ops) {
		size_t i = table.frameAt(params[INDEX_PARAM].getValue());
		bool has = table.nFrames > 0;
		if (ops & OP_MORPH_WT) { table.morph(wtTable::MORPH_WAVE); morphType = 0; }
		if (ops & OP_MORPH_SPECTRUM) { table.morph(wtTable::MORPH_SPECTRUM); morphType = 1; }
		if (ops & OP_MORPH_SPECTRUM_CONSTANT_PHASE) { table.morph(wtTable::MORPH_SPECTRUM_CONSTANT_PHASE); morphType = 2; }
		if (ops & OP_REMOVE_MORPH) { table.deleteMorphing(); morphType = -1; }
		// On a morphed table the whole-table tools process the original frames
		// and the in-betweens are morphed again from them: only the originals
		// are saved, so this is what a reload rebuilds. (Normalize WT is one
		// gain for every frame and morphs the same either way.)
		bool remorph = (ops & (OP_NORMALIZE_ALL_FRAMES | OP_REMOVE_DC | OP_WINDOW_WT | OP_SMOOTH_WT)) && morphType >= 0;
		if (remorph)
			table.deleteMorphing();
		if (ops & OP_NORMALIZE_WT) table.normalize();
		if ((ops & OP_NORMALIZE_FRAME) && has) table.frames[i].normalize();
		if (ops & OP_NORMALIZE_ALL_FRAMES) table.normalizeAllFrames();
		if (ops & OP_REMOVE_DC) table.removeDCOffset();
		if (ops & OP_WINDOW_WT) table.window();
		if ((ops & OP_WINDOW_FRAME) && has) table.frames[i].window();
		if (ops & OP_SMOOTH_WT) table.smooth();
		if ((ops & OP_SMOOTH_FRAME) && has) table.frames[i].smooth();
		if (remorph)
			table.morph(morphType == 0 ? wtTable::MORPH_WAVE : (morphType == 1 ? wtTable::MORPH_SPECTRUM : wtTable::MORPH_SPECTRUM_CONSTANT_PHASE));
		// An edited morphed frame becomes an original, so the edit is saved with the patch.
		if ((ops & (OP_NORMALIZE_FRAME | OP_WINDOW_FRAME | OP_SMOOTH_FRAME)) && has) table.frames[i].morphed = false;
		if (ops & OP_ADD_FRAME) table.addFrame(i);
		if ((ops & OP_REMOVE_FRAME) && has) table.removeFrame(i);
		if (ops & OP_REC_WT) {
			table.loadSample(recCount, recFrameSize, true, iRec.data());
			morphType = -1;
			recBusy = false;
		}
		if (ops & OP_REC_FRAME) {
			if (table.nFrames == 0)
				table.addFrame(0);
			size_t f = table.frameAt(params[INDEX_PARAM].getValue());
			table.frames[f].loadSample(recCount, true, iRec.data());
			table.frames[f].morphed = false;
			recBusy = false;
		}
		table.calcFFT();
		dirty = true;
	}

	// UI thread
	void loadSample(const std::string &path) {
		size_t cycle;
		std::vector<float> data = readMonoAudio(path, cycle);
		if (data.empty())
			return;
		lastPath = path;
		// A frame size stated by the file wins over the one typed on the panel.
		size_t fsz = cycle > 0 ? cycle : (size_t)frameSize;
		postJob([this, data, fsz](wtTable &t) {
			t.loadSample(data.size(), fsz, true, data.data());
			t.calcFFT();
			morphType = -1;
		});
	}

	void loadFrame(const std::string &path) {
		size_t cycle;
		std::vector<float> data = readMonoAudio(path, cycle);
		if (data.empty())
			return;
		lastPath = path;
		float pos = params[INDEX_PARAM].getValue();
		postJob([data, pos](wtTable &t) {
			if (t.nFrames == 0)
				t.addFrame(0);
			wtFrame &f = t.frames[t.frameAt(pos)];
			f.loadSample(data.size(), true, data.data());
			f.morphed = false;
			f.calcFFT();
		});
	}

	void loadPNG(const std::string &path) {
		std::vector<float> data;
		unsigned width = 0;
		if (!readPng(path, data, width) || width == 0)
			return;
		lastPath = path;
		postJob([this, data, width](wtTable &t) {
			t.loadSample(data.size(), width, true, data.data());
			t.calcFFT();
			morphType = -1;
		});
	}

	// Copy of `count` frames from `first`, FS samples each, for the exports.
	std::vector<float> copyFrames(size_t first, size_t count) {
		std::lock_guard<std::mutex> lock(tableMutex);
		std::vector<float> samples;
		for (size_t i = first; i < std::min(first + count, table.nFrames); i++)
			samples.insert(samples.end(), table.frames[i].sample.begin(), table.frames[i].sample.end());
		return samples;
	}

	// Spectrum editor drag on one bin of one frame.
	void editBin(size_t frame, size_t bin, bool isMagnitude, bool zero, float delta) {
		postJob([frame, bin, isMagnitude, zero, delta](wtTable &t) {
			if (frame >= t.nFrames || bin >= FS2)
				return;
			wtFrame &f = t.frames[frame];
			if (isMagnitude)
				f.magnitude[bin] = zero ? 0.f : clamp(f.magnitude[bin] + delta, 0.f, 1.f);
			else
				f.phase[bin] = zero ? 0.f : clamp(f.phase[bin] + delta, -(float)M_PI, (float)M_PI);
			f.morphed = false;
			f.calcIFFT();
		});
	}

	json_t *dataToJson() override {
		json_t *rootJ = BidooModule::dataToJson();
		std::vector<float> wav;
		size_t nFrames = 0;
		{
			std::lock_guard<std::mutex> lock(tableMutex);
			for (size_t i = 0; i < table.nFrames; i++) {
				if (table.frames[i].morphed)
					continue;
				wav.insert(wav.end(), table.frames[i].sample.begin(), table.frames[i].sample.end());
				nFrames++;
			}
			json_object_set_new(rootJ, "morphType", json_integer(morphType));
		}
		json_object_set_new(rootJ, "nFrames", json_integer(nFrames));
		json_object_set_new(rootJ, "wavetable", json_string(rack::string::toBase64((const uint8_t*)wav.data(), wav.size() * sizeof(float)).c_str()));
		json_object_set_new(rootJ, "displayMode", json_integer(displayMode));
		json_object_set_new(rootJ, "displayEditedFrame", json_integer(displayEditedFrame));
		json_object_set_new(rootJ, "displayPlayedFrame", json_integer(displayPlayedFrame));
		json_object_set_new(rootJ, "frameSize", json_integer(frameSize));
		json_object_set_new(rootJ, "hqAntiAliasing", json_boolean(hqAntiAliasing.load()));
		// the folder the file dialogs open in
		json_object_set_new(rootJ, "lastPath", json_string(lastPath.c_str()));
		return rootJ;
	}

	void dataFromJson(json_t *rootJ) override {
		BidooModule::dataFromJson(rootJ);
		json_t *displayModeJ = json_object_get(rootJ, "displayMode");
		// on / off flags: anything else from a hand-edited patch counts as off
		if (displayModeJ) displayMode = json_integer_value(displayModeJ) == 0 ? 0 : 1;
		json_t *displayEditedFrameJ = json_object_get(rootJ, "displayEditedFrame");
		if (displayEditedFrameJ) displayEditedFrame = json_integer_value(displayEditedFrameJ) == 0 ? 0 : 1;
		json_t *displayPlayedFrameJ = json_object_get(rootJ, "displayPlayedFrame");
		if (displayPlayedFrameJ) displayPlayedFrame = json_integer_value(displayPlayedFrameJ) == 0 ? 0 : 1;
		json_t *lastPathJ = json_object_get(rootJ, "lastPath");
		if (lastPathJ && json_string_value(lastPathJ)) lastPath = json_string_value(lastPathJ);
		json_t *frameSizeJ = json_object_get(rootJ, "frameSize");
		if (frameSizeJ) frameSize = std::max((size_t)1, std::min((size_t)json_integer_value(frameSizeJ), MAX_FRAME_SIZE));
		json_t *hqJ = json_object_get(rootJ, "hqAntiAliasing");
		if (hqJ)
			hqAntiAliasing = json_is_true(hqJ);

		size_t nFrames = 0;
		json_t *nFramesJ = json_object_get(rootJ, "nFrames");
		if (nFramesJ) nFrames = std::min((size_t)json_integer_value(nFramesJ), (size_t)NF);
		json_t *morphTypeJ = json_object_get(rootJ, "morphType");
		int mt = morphTypeJ ? json_integer_value(morphTypeJ) : -1;
		json_t *wavJ = json_object_get(rootJ, "wavetable");
		std::vector<uint8_t> bytes;
		if (wavJ && json_string_value(wavJ))
			bytes = rack::string::fromBase64(json_string_value(wavJ));
		if (bytes.size() != nFrames * FS * sizeof(float))
			nFrames = 0;

		{
			std::lock_guard<std::mutex> lock(tableMutex);
			table.loadSample(nFrames * FS, FS, false, (const float*)bytes.data());
			morphType = mt;
			if (mt >= 0 && mt <= 2)
				table.morph((wtTable::MorphMode)mt);
			table.calcFFT();
		}
		dirty = true;
		requestRebuild();
	}

	void onReset() override {
		lastPath = "";
		postJob([this](wtTable &t) {
			t.reset();
			morphType = -1;
		});
		dirty = true;
	}
};

void LIMONADE::process(const ProcessArgs &args) {
	// Take the newest play table, once the worker has freed the one before and
	// the last crossfade is over; the one playing until now fades out (10 ms).
	if (!previous && pending.load(std::memory_order_relaxed) && !retired.load(std::memory_order_acquire)) {
		wtPlayTable *p = pending.exchange(nullptr, std::memory_order_acq_rel);
		if (p) {
			if (current && current->nFrames > 0 && p->nFrames > 0 && outputs[OUT].isConnected()) {
				previous = current;
				previousGain = 1.f;
			}
			else
				retired.store(current, std::memory_order_release);
			current = p;
		}
	}

	uint32_t ops = 0;
	bool recWtPressed = false;
	bool recFramePressed = false;
	if (buttonDivider.process()) {
		if (displayModeTrigger.process(params[DISPLAYMODE_PARAM].getValue()))
			displayMode = (displayMode == 0) ? 1 : 0;
		if (displayEditedFrameTrigger.process(params[DISPLAYEDITEDFRAME_PARAM].getValue()))
			displayEditedFrame = (displayEditedFrame == 0) ? 1 : 0;
		if (displayPlayedFrameTrigger.process(params[DISPLAYPLAYEDFRAME_PARAM].getValue()))
			displayPlayedFrame = (displayPlayedFrame == 0) ? 1 : 0;

		auto button = [&](dsp::SchmittTrigger &trigger, int param, uint32_t op) {
			if (trigger.process(params[param].getValue()))
				ops |= op;
		};
		button(morphWtTrigger, MORPHWT_PARAM, OP_MORPH_WT);
		button(morphSpectrumTrigger, MORPHSPECTRUM_PARAM, OP_MORPH_SPECTRUM);
		button(morphSpectrumPhaseConstantTrigger, MORPHSPECTRUMCONSTANTPHASE_PARAM, OP_MORPH_SPECTRUM_CONSTANT_PHASE);
		button(removeMorphingTrigger, REMOVEMORPH_PARAM, OP_REMOVE_MORPH);
		button(normalizeWtTrigger, NORMALIZEWT_PARAM, OP_NORMALIZE_WT);
		button(normalizeFrameTrigger, NORMALIZEFRAME_PARAM, OP_NORMALIZE_FRAME);
		button(normalizeAllFramesTrigger, NORMALIZEALLFRAMES_PARAM, OP_NORMALIZE_ALL_FRAMES);
		button(removeDCTrigger, REMOVEDC_PARAM, OP_REMOVE_DC);
		button(windowWtTrigger, WINDOWWT_PARAM, OP_WINDOW_WT);
		button(windowFrameTrigger, WINDOWFRAME_PARAM, OP_WINDOW_FRAME);
		button(smoothWtTrigger, SMOOTHWT_PARAM, OP_SMOOTH_WT);
		button(smoothFrameTrigger, SMOOTHFRAME_PARAM, OP_SMOOTH_FRAME);
		button(addFrameTrigger, ADDFRAME_PARAM, OP_ADD_FRAME);
		button(removeFrameTrigger, REMOVEFRAME_PARAM, OP_REMOVE_FRAME);

		recWtPressed = recWtTrigger.process(params[RECWT_PARAM].getValue());
		recFramePressed = recFrameTrigger.process(params[RECFRAME_PARAM].getValue());
	}
	if (!recWt && !recFrame && !recBusy) {
		size_t fsz = frameSize;
		if (recWtPressed) {
			recWt = true;
			recFrameSize = fsz;
			recTarget = fsz * NF;
		}
		else if (recFramePressed) {
			recFrame = true;
			recFrameSize = fsz;
			recTarget = fsz;
		}
		recIndex = 0;
	}
	if (recWt || recFrame) {
		iRec[recIndex++] = inputs[IN].getVoltage() * 0.1f;
		if (recIndex >= recTarget) {
			recCount = recIndex;
			recBusy = true;
			ops |= recWt ? OP_REC_WT : OP_REC_FRAME;
			recWt = recFrame = false;
		}
	}
	lights[RECWT_LIGHT].setBrightness(recWt ? 1.f : 0.f);
	lights[RECFRAME_LIGHT].setBrightness(recFrame ? 1.f : 0.f);

	if (ops)
		pendingOps.fetch_or(ops, std::memory_order_release);

	int channels = std::max(inputs[PITCH_INPUT].getChannels(), 1);
	int voices = clamp((int)std::round(params[UNISSON_PARAM].getValue()), 1, MAX_VOICES);
	int lanes = channels * voices;
	int groups = (lanes + 3) / 4;

	// Unison voices start at random phases, so they do not sum as one voice.
	if (channels != lastChannels || voices != lastVoices) {
		for (int g = 0; g < groups; g++)
			for (int j = 0; j < 4; j++)
				oscillators[g].phase[j] = voices > 1 ? rack::random::uniform() : 0.f;
		for (int lane = 0; lane < MAX_GROUPS * 4; lane++) {
			int l = std::min(lane, lanes - 1);
			laneChannel[lane] = l / voices;
			laneVoice[lane] = l % voices;
		}
		lastChannels = channels;
		lastVoices = voices;
	}

	outputs[OUT].setChannels(channels);
	// nothing to play, or nobody listening (recording goes on above)
	if (!current || current->nFrames == 0 || !outputs[OUT].isConnected()) {
		if (previous) {
			retired.store(previous, std::memory_order_release);
			previous = nullptr;
		}
		playedPos.store(clamp(params[WTINDEX_PARAM].getValue() + inputs[WTINDEX_INPUT].getPolyVoltage(0) * params[WTINDEXATT_PARAM].getValue() * 0.1f, 0.f, 1.f), std::memory_order_relaxed);
		for (int c = 0; c < channels; c++)
			outputs[OUT].setVoltage(0.f, c);
		return;
	}

	float freqParam = params[FREQ_PARAM].getValue() / 12.f + dsp::quadraticBipolar(params[FINE_PARAM].getValue()) * 0.25f;
	float fmParam = dsp::quadraticBipolar(params[FM_PARAM].getValue());
	bool fmConnected = inputs[FM_INPUT].isConnected();
	float wtParam = params[WTINDEX_PARAM].getValue();
	float wtAtt = params[WTINDEXATT_PARAM].getValue() * 0.1f;
	float urParam = params[UNISSONRANGE_PARAM].getValue();
	// Mipmap level k keeps 1024 >> k harmonics: the lowest level that does not
	// alias at frequency f is ceil(log2(f * FS / sampleRate)). Over the upper
	// half of that octave the next level fades in, so the top harmonics fade
	// out with the pitch instead of dropping at the boundary.
	if (args.sampleRate != levelSampleRate) {
		levelBase = std::log2(dsp::FREQ_C4 * FS / args.sampleRate);
		levelSampleRate = args.sampleRate;
	}

	float pitch[16], pos[16], range[16], sync[16];
	for (int c = 0; c < channels; c++) {
		pitch[c] = freqParam + inputs[PITCH_INPUT].getVoltage(c);
		if (fmConnected)
			pitch[c] += fmParam * inputs[FM_INPUT].getPolyVoltage(c);
		pos[c] = clamp(wtParam + inputs[WTINDEX_INPUT].getPolyVoltage(c) * wtAtt, 0.f, 1.f);
		range[c] = clamp(urParam + inputs[UNISSONRANGE_INPUT].getPolyVoltage(c) * 0.002f, 0.f, 0.02f);
		sync[c] = inputs[SYNC_INPUT].getPolyVoltage(c);
	}
	playedPos.store(pos[0], std::memory_order_relaxed);

	// Detune per voice, in units of the voices range.
	static const float detune[MAX_VOICES + 1][MAX_VOICES] = {{0.f, 0.f, 0.f}, {0.f, 0.f, 0.f}, {-1.f, 1.f, 0.f}, {0.f, 1.f, -1.f}};
	// the switch, or a positive voltage at its jack, selects hard sync
	bool soft = params[SYNC_PARAM].getValue() + inputs[SYNCMODE_INPUT].getVoltage() <= 0.f;
	bool syncConnected = inputs[SYNC_INPUT].isConnected();
	// switching the option: each way starts its corrections from silence
	const bool hq = hqAntiAliasing.load(std::memory_order_relaxed);
	if (hq != hqRunning) {
		for (int g = 0; g < MAX_GROUPS; g++) {
			hqBlep[g].reset();
			oscillators[g].minBLEP = dsp::MinBlepGenerator<16, 16, float_4>();
		}
		hqRunning = hq;
	}
	float sum[16] = {};

	for (int g = 0; g < groups; g++) {
		int n = std::min(4, lanes - 4 * g);
		float_4 p, ps, sy;
		for (int j = 0; j < 4; j++) {
			int c = laneChannel[4 * g + j];
			int v = laneVoice[4 * g + j];
			p[j] = pitch[c] + detune[voices][v] * range[c];
			ps[j] = pos[c];
			sy[j] = sync[c];
		}
		float_4 freq = dsp::FREQ_C4 * dsp::exp2_taylor5(p + 30.f) / 1073741824.f;
		float_4 lv = p + levelBase;
		wtOscillator<float_4> &osc = oscillators[g];
		osc.soft = soft;
		osc.syncEnabled = syncConnected;
		float_4 level, w, out;
		if (hq) {
			LimonadeHQ::levels(lv, level, w);
			out = LimonadeHQ::process(osc, hqBlep[g], current, args.sampleTime, freq, ps, level, w, sy, n);
			if (previous)
				out += (osc.readNow(previous, ps, level, w, n) - out) * previousGain;
			hqBlep[g].push(out.s);
			hqBlep[g].pull(out.s);
		}
		else {
			float_4 k0 = simd::floor(lv);
			level = simd::clamp(k0 + 1.f, 0.f, (float)(WT_LEVELS - 1));
			w = simd::clamp(2.f * (lv - k0) - 1.f, 0.f, 1.f);
			w = simd::ifelse(k0 + 1.f < 0.f, float_4(0.f), w);
			out = osc.process(current, args.sampleTime, freq, ps, level, w, sy, n);
			if (previous)
				out += (osc.readNow(previous, ps, level, w, n) - out) * previousGain;
		}
		for (int j = 0; j < n; j++)
			sum[laneChannel[4 * g + j]] += out[j];
	}

	float gain = 5.f / voices;
	for (int c = 0; c < channels; c++)
		outputs[OUT].setVoltage(clamp(sum[c] * gain, -10.f, 10.f), c);

	if (previous) {
		previousGain -= 1.f / (0.01f * args.sampleRate);
		if (previousGain <= 0.f) {
			retired.store(previous, std::memory_order_release);
			previous = nullptr;
		}
	}
}

struct LIMONADEBinsDisplay : OpaqueWidget {
	LIMONADE *module;
	const float width = 420.0f;
	const float heightMagn = 70.0f;
	const float heightPhas = 50.0f;
	const float graphGap = 30.0f;
	float zoomWidth = width * 28.0f;
	float zoomLeftAnchor = 0.0f;
	int refIdx = 0;
	float refY = 0.0f;
	float refX = 0.0f;
	bool write = false;
	float scrollLeftAnchor = 0.0f;
	bool scroll = false;

	// Copied from the table under its lock at each draw.
	size_t nFrames = 0;
	size_t editedFrame = 0;
	std::vector<float> magnitude, phase, editedSample, playedSample;

	LIMONADEBinsDisplay() {
		magnitude.resize(FS2);
		phase.resize(FS2);
		editedSample.resize(FS);
		playedSample.resize(FS);
	}

	void onButton(const event::Button &e) override {
		refX = e.pos.x;
		refY = e.pos.y;
		refIdx = ((e.pos.x - zoomLeftAnchor)/zoomWidth)*(float)FS2;
		if (refY<(heightMagn + heightPhas + graphGap)) {
			scroll = false;
		}
		else {
			if ((refX>scrollLeftAnchor) && (refX<scrollLeftAnchor+20)) scroll = true;
		}
		OpaqueWidget::onButton(e);
	}

  void onDragStart(const event::DragStart &e) override {
		APP->window->cursorLock();
		OpaqueWidget::onDragStart(e);
	}

	void onDragMove(const event::DragMove &e) override {
		if ((!scroll) && (nFrames>0) && (refIdx >= 0)) {
			bool zero = (APP->window->getMods() & RACK_MOD_MASK) == GLFW_MOD_CONTROL;
			float delta = -e.mouseDelta.y/(250/APP->scene->rackScroll->zoomWidget->zoom);
			if (refY<=heightMagn)
				module->editBin(editedFrame, refIdx, true, zero, delta);
			else if (refY>=heightMagn+graphGap)
				module->editBin(editedFrame, refIdx, false, zero, delta);
		}
		else {
				scrollLeftAnchor = clamp(scrollLeftAnchor + e.mouseDelta.x / APP->scene->rackScroll->zoomWidget->zoom, 0.0f,width-20.0f);
				zoomLeftAnchor = rescale(scrollLeftAnchor, 0.0f, width-20.0f, 0.0f, (width - zoomWidth)*0.5f);
		}
		OpaqueWidget::onDragMove(e);
	}

  void onDragEnd(const event::DragEnd &e) override {
    APP->window->cursorUnlock();
    OpaqueWidget::onDragEnd(e);
  }

	// what was copied last: copied again only when one of these changes
	uint32_t copiedVersion = 0;
	size_t copiedEdited = (size_t)-1, copiedPlayed = (size_t)-1;
	bool copiedOnce = false;

	static size_t frameAt(float pos, size_t n) {
		return n == 0 ? 0 : std::min((size_t)(clamp(pos, 0.f, 1.f) * (n - 1)), n - 1);
	}

	// true if something new was copied
	bool copyFromTable() {
		uint32_t version = module->tableVersion.load();
		size_t n = module->tableFrames.load();
		size_t e = frameAt(module->params[LIMONADE::INDEX_PARAM].getValue(), n);
		size_t p = frameAt(module->playedPos, n);
		if (copiedOnce && version == copiedVersion && e == copiedEdited && p == copiedPlayed)
			return false;
		// the worker holds the lock through whole edits: keep the last copy
		// (our own buffers) and try again at the next frame
		std::unique_lock<std::mutex> lock(module->tableMutex, std::try_to_lock);
		if (!lock.owns_lock())
			return false;
		copiedOnce = true;
		copiedVersion = version;
		copiedEdited = e;
		copiedPlayed = p;
		const wtTable &table = module->table;
		nFrames = table.nFrames;
		if (nFrames == 0)
			return true;
		editedFrame = table.frameAt(module->params[LIMONADE::INDEX_PARAM].getValue());
		const wtFrame &edited = table.frames[editedFrame];
		std::copy(edited.magnitude.begin(), edited.magnitude.end(), magnitude.begin());
		std::copy(edited.phase.begin(), edited.phase.end(), phase.begin());
		std::copy(edited.sample.begin(), edited.sample.end(), editedSample.begin());
		const wtFrame &played = table.frames[table.frameAt(module->playedPos)];
		std::copy(played.sample.begin(), played.sample.end(), playedSample.begin());
		return true;
	}

	void drawWave(const DrawArgs& args, const std::vector<float> &sample, NVGcolor color) {
		nvgStrokeColor(args.vg, color);
		float invNbSample = 1.f / (float)sample.size();
		nvgBeginPath(args.vg);
		for (size_t i = 0; i < sample.size(); i++) {
			float x = (float)i * invNbSample  * 420.f;
			float y = (-1.f)*sample[i] * 18.f + 35.f;
			if (i == 0)
				nvgMoveTo(args.vg, x, y);
			else
				nvgLineTo(args.vg, x, y);
		}
		nvgLineCap(args.vg, NVG_MITER);
		nvgStrokeWidth(args.vg, 1);
		nvgGlobalCompositeOperation(args.vg, NVG_LIGHTER);
		nvgStroke(args.vg);
	}

	// the drawing, into the framebuffer: redrawn only when the copy, the
	// scroll or the display switches change
	void drawContent(const DrawArgs& args) {
		if (!module)
			return;
		nvgSave(args.vg);
		size_t tag = 1;

		Rect b = Rect(Vec(zoomLeftAnchor, 0), Vec(zoomWidth, heightMagn + graphGap + heightPhas));
		nvgScissor(args.vg, 0, b.pos.y, width, heightMagn + graphGap + heightPhas + 12);

		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0, heightMagn + heightPhas + graphGap + 4, width, 8, 2);
		nvgFillColor(args.vg, nvgRGBA(220,220,220,80));
		nvgFill(args.vg);

		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, scrollLeftAnchor, heightMagn + heightPhas + graphGap + 4, 20, 8, 2);
		nvgFillColor(args.vg, nvgRGBA(220,220,220,255));
		nvgFill(args.vg);

		nvgFontSize(args.vg, 16.0f);
		nvgFillColor(args.vg, YELLOW_BIDOO);

		nvgText(args.vg, 130.0f, heightMagn + graphGap * 0.5f + 4, "▲ Magnitude ▼ Phase", NULL);

		if (nFrames > 0) {
			nvgText(args.vg, 0.0f, heightMagn + graphGap * 0.5f + 4, ("Frame " + to_string(editedFrame + 1) + " / " + to_string(nFrames)).c_str(), NULL);
			float binW = b.size.x * IFS2;
			// the octave marks (bins 1, 2, 4...), one path
			nvgBeginPath(args.vg);
			for (size_t i = 0; i < FS2/2; i++) {
				if (i == tag) {
					float x = b.pos.x + b.size.x * (float)i * IFS2;
					nvgRect(args.vg, x, 0, binW, heightMagn);
					nvgRect(args.vg, x, heightMagn + graphGap, binW, heightPhas);
					tag *= 2;
				}
			}
			nvgFillColor(args.vg, nvgRGBA(45, 114, 143, 100));
			nvgFill(args.vg);
			// every visible bin's magnitude and phase bars, one path
			nvgBeginPath(args.vg);
			for (size_t i = 0; i < FS2/2; i++) {
				float x = b.pos.x + b.size.x * (float)i * IFS2;
				if (x >= width)
					break;
				if (x + binW < 0.f)
					continue;
				float m = heightMagn * magnitude[i];
				nvgRect(args.vg, x + 1, heightMagn - m, binW - 2, m);
				float ph = heightPhas * 0.5f * phase[i] * IM_PI;
				nvgRect(args.vg, x + 1, heightMagn + graphGap + heightPhas * 0.5f - ph, binW - 2, ph);
			}
			nvgStrokeColor(args.vg, nvgRGBA(45, 114, 143, 100));
			nvgFillColor(args.vg, YELLOW_BIDOO);
			nvgLineCap(args.vg, NVG_MITER);
			nvgStrokeWidth(args.vg, 2);
			nvgStroke(args.vg);
			nvgFill(args.vg);
		}

		nvgResetScissor(args.vg);

		if (nFrames > 0) {
			if (module->displayPlayedFrame == 0)
				drawWave(args, playedSample, RED_BIDOO);
			if (module->displayEditedFrame == 0)
				drawWave(args, editedSample, GREEN_BIDOO);
		}
		nvgRestore(args.vg);
	}

	struct Canvas : Widget {
		LIMONADEBinsDisplay *owner = nullptr;
		void draw(const DrawArgs &args) override {
			owner->drawContent(args);
		}
	};
	// shown in the light layer, as the display always was
	struct Framebuffer : FramebufferWidget {
		void draw(const DrawArgs &args) override {}
		void drawLayer(const DrawArgs &args, int layer) override {
			if (layer == 1)
				FramebufferWidget::draw(args);
		}
	};
	Framebuffer *fb = nullptr;
	float drawnScroll = -1.f;
	int drawnPlayed = -1, drawnEdited = -1;

	// called once the display has its size
	void setup() {
		fb = new Framebuffer();
		fb->box.size = box.size;
		addChild(fb);
		Canvas *canvas = new Canvas();
		canvas->owner = this;
		canvas->box.size = box.size;
		fb->addChild(canvas);
	}

	void step() override {
		if (module && fb) {
			bool changed = copyFromTable();
			if (changed || drawnScroll != zoomLeftAnchor || drawnPlayed != module->displayPlayedFrame || drawnEdited != module->displayEditedFrame) {
				drawnScroll = zoomLeftAnchor;
				drawnPlayed = module->displayPlayedFrame;
				drawnEdited = module->displayEditedFrame;
				fb->setDirty();
			}
		}
		OpaqueWidget::step();
	}

};

struct LIMONADEWavDisplay : OpaqueWidget {
	LIMONADE *module;
	const float width = 130.0f;
	const float height = 130.0f;
	int refIdx = 0;
	float alpha1 = 25.0f;
	float alpha2 = 35.0f;
	float a1 = alpha1 * M_PI/180.0f;
	float a2 = alpha2 * M_PI/180.0f;
	float ca1 = cos(a1);
	float sa1 = sin(a1);
	float ca2 = cos(a2);
	float sa2 = sin(a2);

	// The 3D view draws at most this many frames and points per frame.
	static const size_t MAX_LINES = 64;
	static const size_t LINE_POINTS = 128;
	static const size_t FRAME_POINTS = 512;

	// Copied from the table under its lock at each draw.
	size_t nFrames = 0;
	size_t editedFrame = 0;
	size_t playedFrame = 0;
	std::vector<size_t> lineFrames;
	std::vector<bool> lineMorphed;
	std::vector<float> lines, edited, played;

	LIMONADEWavDisplay() {
		lines.resize(MAX_LINES * LINE_POINTS);
		edited.resize(FRAME_POINTS);
		played.resize(FRAME_POINTS);
	}

	void onButton(const event::Button &e) override {
			OpaqueWidget::onButton(e);
	}

	void onDragStart(const event::DragStart &e) override {
		APP->window->cursorLock();
		OpaqueWidget::onDragStart(e);
	}

	void onDragMove(const event::DragMove &e) override {
		alpha1+=e.mouseDelta.y;
		alpha2-=e.mouseDelta.x;
		if (alpha1>90) alpha1=90;
		if (alpha1<-90) alpha1=-90;
		if (alpha2>360) alpha2-=360;
		if (alpha2<0) alpha2+=360;

		a1 = alpha1 * M_PI/180.0f;
		a2 = alpha2 * M_PI/180.0f;
		ca1 = cos(a1);
		sa1 = sin(a1);
		ca2 = cos(a2);
		sa2 = sin(a2);
		OpaqueWidget::onDragMove(e);
	}

	void onDragEnd(const event::DragEnd &e) override {
		APP->window->cursorUnlock();
		OpaqueWidget::onDragEnd(e);
	}

	uint32_t copiedVersion = 0;
	size_t copiedEdited = (size_t)-1, copiedPlayed = (size_t)-1;
	bool copiedOnce = false;

	// copied again only when the table, or the frames shown, change
	void copyFromTable() {
		uint32_t version = module->tableVersion.load();
		size_t n = module->tableFrames.load();
		size_t e = LIMONADEBinsDisplay::frameAt(module->params[LIMONADE::INDEX_PARAM].getValue(), n);
		size_t p = LIMONADEBinsDisplay::frameAt(module->playedPos, n);
		if (copiedOnce && version == copiedVersion && e == copiedEdited && p == copiedPlayed)
			return;
		// the worker holds the lock through whole edits: draw the last copy
		// (our own buffers) and try again at the next frame
		std::unique_lock<std::mutex> lock(module->tableMutex, std::try_to_lock);
		if (!lock.owns_lock())
			return;
		copiedOnce = true;
		copiedVersion = version;
		copiedEdited = e;
		copiedPlayed = p;
		const wtTable &table = module->table;
		nFrames = table.nFrames;
		lineFrames.clear();
		lineMorphed.clear();
		if (nFrames == 0)
			return;
		size_t step = (nFrames + MAX_LINES - 1) / MAX_LINES;
		for (size_t f = 0, l = 0; f < nFrames; f += step, l++) {
			lineFrames.push_back(f);
			lineMorphed.push_back(table.frames[f].morphed);
			for (size_t i = 0; i < LINE_POINTS; i++)
				lines[l * LINE_POINTS + i] = table.frames[f].sample[i * (FS / LINE_POINTS)];
		}
		editedFrame = table.frameAt(module->params[LIMONADE::INDEX_PARAM].getValue());
		playedFrame = table.frameAt(module->playedPos);
		for (size_t i = 0; i < FRAME_POINTS; i++) {
			edited[i] = table.frames[editedFrame].sample[i * (FS / FRAME_POINTS)];
			played[i] = table.frames[playedFrame].sample[i * (FS / FRAME_POINTS)];
		}
	}

	void drawLine(const DrawArgs& args, const float *points, size_t count, size_t frame) {
		float y3D = 10.0f * frame / nFrames - 5.0f;
		nvgBeginPath(args.vg);
		for (size_t i = 0; i < count; i++) {
			float x3D = 10.0f * i / count - 5.0f;
			float z3D = -points[i];
			float y2D = z3D*ca1-(ca2*y3D-sa2*x3D)*sa1+5.0f;
			float x2D = ca2*x3D+sa2*y3D+7.5f;
			if (i == 0)
				nvgMoveTo(args.vg, 10.0f * x2D, 10.0f * y2D);
			else
				nvgLineTo(args.vg, 10.0f * x2D, 10.0f * y2D);
		}
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			if (module && (module->displayMode == 0)) {
				copyFromTable();
				nvgSave(args.vg);

				nvgFontSize(args.vg, 8.0f);
				nvgFillColor(args.vg, YELLOW_BIDOO);
				nvgStrokeWidth(args.vg, 1.0f);

				nvgText(args.vg, width+2, height-10, ("V=" + to_string((int)module->params[LIMONADE::UNISSON_PARAM].getValue())).c_str(), NULL);

				// Back to front.
				for (size_t n = lineFrames.size(); n-- > 0; ) {
					drawLine(args, &lines[n * LINE_POINTS], LINE_POINTS, lineFrames[n]);
					nvgStrokeColor(args.vg, nvgRGBA(255, 233, 0, lineMorphed[n] ? 15 : 50));
					nvgStroke(args.vg);
				}

				if (nFrames>0) {
					drawLine(args, edited.data(), FRAME_POINTS, editedFrame);
					nvgStrokeColor(args.vg, GREEN_BIDOO);
					nvgStroke(args.vg);

					drawLine(args, played.data(), FRAME_POINTS, playedFrame);
					nvgStrokeColor(args.vg, RED_BIDOO);
					nvgStroke(args.vg);
				}

				nvgRestore(args.vg);
			}
		}
		Widget::drawLayer(args, layer);
	}

};

struct LIMONADEFrameSizeTextField : LedDisplayTextField {
	LIMONADE *module;

	void step() override {
		LedDisplayTextField::step();
		if (module && module->dirty) {
			setText(std::to_string(module->frameSize));
			module->dirty = false;
		}
	}

	void onChange(const event::Change &e) override {
		LedDisplayTextField::onChange(e);
		if (!module)
			return;
		long long val = 0;
		std::istringstream(getText()) >> val;
		if (val >= 1)
			module->frameSize = std::min((size_t)val, MAX_FRAME_SIZE);
	};

	void onDeselect(const DeselectEvent &e) override {
		// Show the value actually used.
		if (module)
			setText(std::to_string(module->frameSize));
		LedDisplayTextField::onDeselect(e);
	}
};

struct LIMONADEFrameSizeDisplay : LedDisplay {
	void setModule(LIMONADE* module) {
		LIMONADEFrameSizeTextField* textField = createWidget<LIMONADEFrameSizeTextField>(Vec(2.0f, -6.0f));
		textField->box.size = box.size;
		textField->multiline = false;
		textField->module = module;
		addChild(textField);
	}
};

struct moduleDisplayModeItem : MenuItem {
	LIMONADE *module;
	void onAction(const event::Action &e) override {
		module->displayMode = (module->displayMode == 0) ? 1 : 0;
	}
};

struct moduleDisplayEditedFrameItem : MenuItem {
	LIMONADE *module;
	void onAction(const event::Action &e) override {
		module->displayEditedFrame = (module->displayEditedFrame == 0) ? 1 : 0;
	}
};

struct moduleDisplayPlayedFrameItem : MenuItem {
	LIMONADE *module;
	void onAction(const event::Action &e) override {
		module->displayPlayedFrame = (module->displayPlayedFrame == 0) ? 1 : 0;
	}
};

// Asks for a file path; empty if cancelled. Saving adds `ext` when the name has none.
static std::string limonadeFileDialog(LIMONADE *module, osdialog_file_action action, const char *filterSpec, const std::string &defaultName = "", const std::string &ext = "") {
	std::string dir = module->lastPath.empty() ? asset::user("") : rack::system::getDirectory(module->lastPath);
	osdialog_filters* filters = osdialog_filters_parse(filterSpec);
	char *path = osdialog_file(action, dir.c_str(), action == OSDIALOG_SAVE ? defaultName.c_str() : NULL, filters);
	osdialog_filters_free(filters);
	std::string result;
	if (path) {
		result = path;
		free(path);
	}
	if (!result.empty() && !ext.empty() && rack::string::lowercase(rack::system::getExtension(result)) != ext)
		result += ext;
	return result;
}

// Every frame as played (morphed ones included), FS samples each, one after the other.
struct moduleSaveWavetableAsWavItem : MenuItem {
	LIMONADE *module;
	void onAction(const event::Action &e) override {
		std::vector<float> samples = module->copyFrames(0, NF);
		if (samples.empty())
			return;
		std::string path = limonadeFileDialog(module, OSDIALOG_SAVE, WAV_FILTERS, "wavetable.wav", ".wav");
		if (!path.empty())
			writeWav(samples, APP->engine->getSampleRate(), path);
	}
};

// The edited frame: the one the Edited frame knob points at, shown in the editor.
struct moduleSaveFrameAsWavItem : MenuItem {
	LIMONADE *module;
	void onAction(const event::Action &e) override {
		size_t frame;
		{
			std::lock_guard<std::mutex> lock(module->tableMutex);
			frame = module->table.frameAt(module->params[LIMONADE::INDEX_PARAM].getValue());
		}
		std::vector<float> samples = module->copyFrames(frame, 1);
		if (samples.empty())
			return;
		std::string path = limonadeFileDialog(module, OSDIALOG_SAVE, WAV_FILTERS, "frame " + std::to_string(frame + 1) + ".wav", ".wav");
		if (!path.empty())
			writeWav(samples, APP->engine->getSampleRate(), path);
	}
};

struct moduleSaveWavetableAsPngItem : MenuItem {
	LIMONADE *module;
	void onAction(const event::Action &e) override {
		std::vector<float> samples = module->copyFrames(0, NF);
		if (samples.empty())
			return;
		std::string path = limonadeFileDialog(module, OSDIALOG_SAVE, PNG_FILTERS, "wavetable.png", ".png");
		if (!path.empty())
			writePng(samples, path);
	}
};

// Opens the file dialog after the click is over, from step(): a modal dialog
// opened inside the mouse press swallows the release and leaves the button
// held, so the next click does not register.
template <int KIND>
struct LimonadeBlueBtnLoad : BlueBtn {
	bool openDialog = false;

	void onDragEnd(const DragEndEvent &e) override {
		BlueBtn::onDragEnd(e);
		if (e.button == GLFW_MOUSE_BUTTON_LEFT)
			openDialog = true;
	}

	void step() override {
		BlueBtn::step();
		if (!openDialog)
			return;
		openDialog = false;
		LIMONADE *module = getParamQuantity() ? dynamic_cast<LIMONADE*>(getParamQuantity()->module) : NULL;
		if (!module)
			return;
		std::string path = limonadeFileDialog(module, OSDIALOG_OPEN, KIND == 1 ? PNG_FILTERS : AUDIO_FILTERS);
		if (path.empty())
			return;
		if (KIND == 0) module->loadSample(path);
		else if (KIND == 1) module->loadPNG(path);
		else module->loadFrame(path);
	}
};
typedef LimonadeBlueBtnLoad<0> LimonadeBlueBtnLoadSample;
typedef LimonadeBlueBtnLoad<1> LimonadeBlueBtnLoadPNG;
typedef LimonadeBlueBtnLoad<2> LimonadeBlueBtnLoadFrame;

struct LIMONADEWidget : BidooWidget {
	LIMONADEWidget(LIMONADE *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/LIMONADE.svg"));

		theme::addScrews(this);

		// The panel of tools/panels/limonade.py: the old arrangement. Left: the spectrum and wave displays in the panel's
		// screens, the frame size display, the edited frame knob and the keypad of edit buttons, the d, e, p buttons by the
		// title: all specific, at their old corners. Right: five columns (UNI, FREQ, FINE, FM, SCAN), each a knob over its
		// CV jack joined by the panel's line, with the unison range and scan amount trimpots, the SYNC box, the sync mode
		// switch and its tiny CV jack, IN and OUT. The columns are the old lines and boxes (COL in limonade.py); the CV
		// jacks go on the second row and IN and OUT on the bottom row, the knob rows keep their old tops.

		// the spectrum and wave displays, inside the panel's screens (SPECTRUM, WAVE in limonade.py), and the frame size
  	{
  		LIMONADEBinsDisplay *display = new LIMONADEBinsDisplay();
  		display->module = module;
  		display->box = theme::specificRect(15, 33, 500, 164);
  		display->setup();
  		addChild(display);
  	}

  	{
  		LIMONADEWavDisplay *display = new LIMONADEWavDisplay();
  		display->module = module;
  		display->box = theme::specificRect(11, 235, 150, 110);
  		addChild(display);
  	}

  	{
			LIMONADEFrameSizeDisplay* frameSizeDisplay = createWidget<LIMONADEFrameSizeDisplay>(Vec());
			frameSizeDisplay->box = theme::specificRect(170, 208, 45, 19);
			frameSizeDisplay->setModule(module);
			addChild(frameSizeDisplay);
  	}

		// the keypad: blue edit buttons and red record buttons with their lights, kept as they were (their captions and
		// colours say what they do), at their old corners; the d, e, p display buttons by the title
		BlueBtn *loadSampleParam = theme::atCorner(createParam<LimonadeBlueBtnLoadSample>(Vec(), module, LIMONADE::LOADSAMPLE_PARAM), 170, 240);
		loadSampleParam->caption = "≈";
		addParam(loadSampleParam);

		BlueBtn *loadPngParam = theme::atCorner(createParam<LimonadeBlueBtnLoadPNG>(Vec(), module, LIMONADE::LOADPNG_PARAM), 190, 240);
		loadPngParam->caption = "☺";
		addParam(loadPngParam);

		BlueBtn *loadFrameParam = theme::atCorner(createParam<LimonadeBlueBtnLoadFrame>(Vec(), module, LIMONADE::LOADFRAME_PARAM), 210, 240);
		loadFrameParam->caption = "~";
		addParam(loadFrameParam);

		BlueBtn *morphWtParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::MORPHWT_PARAM), 170, 260);
		morphWtParam->caption = "≡";
		addParam(morphWtParam);

		BlueBtn *morphSpectrumParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::MORPHSPECTRUM_PARAM), 190, 260);
		morphSpectrumParam->caption = "∞";
		addParam(morphSpectrumParam);

		BlueBtn *morphSpectrumPhaseConstantParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::MORPHSPECTRUMCONSTANTPHASE_PARAM), 210, 260);
		morphSpectrumPhaseConstantParam->caption = "Փ";
		addParam(morphSpectrumPhaseConstantParam);

		BlueBtn *removeMorphingParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::REMOVEMORPH_PARAM), 230, 260);
		removeMorphingParam->caption = "Ø";
		addParam(removeMorphingParam);

		BlueBtn *normalizeAllFramesParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::NORMALIZEALLFRAMES_PARAM), 170, 280);
		normalizeAllFramesParam->caption = "↕";
		addParam(normalizeAllFramesParam);

		BlueBtn *removeDCParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::REMOVEDC_PARAM), 190, 280);
		removeDCParam->caption = "↨";
		addParam(removeDCParam);

		BlueBtn *normalizeWtParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::NORMALIZEWT_PARAM), 210, 280);
		normalizeWtParam->caption = "↕≈";
		addParam(normalizeWtParam);

		BlueBtn *normalizeFrameParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::NORMALIZEFRAME_PARAM), 230, 280);
		normalizeFrameParam->caption = "↕~";
		addParam(normalizeFrameParam);

		BlueBtn *windowWtParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::WINDOWWT_PARAM), 170, 300);
		windowWtParam->caption = "∩≈";
		addParam(windowWtParam);

		BlueBtn *smoothWtParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::SMOOTHWT_PARAM), 190, 300);
		smoothWtParam->caption = "ƒ≈";
		addParam(smoothWtParam);

		BlueBtn *windowFrameParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::WINDOWFRAME_PARAM), 210, 300);
		windowFrameParam->caption = "∩~";
		addParam(windowFrameParam);

		BlueBtn *smoothFrameParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::SMOOTHFRAME_PARAM), 230, 300);
		smoothFrameParam->caption = "ƒ~";
		addParam(smoothFrameParam);

		BlueBtn *addFrameParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::ADDFRAME_PARAM), 170, 320);
		addFrameParam->caption = "+";
		addParam(addFrameParam);

		BlueBtn *removeFrameParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::REMOVEFRAME_PARAM), 190, 320);
		removeFrameParam->caption = "-";
		addParam(removeFrameParam);

		BlueBtn *displayModeParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::DISPLAYMODE_PARAM), 355, 8);
		displayModeParam->caption = "d";
		addParam(displayModeParam);

		BlueBtn *displayEditedFrameParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::DISPLAYEDITEDFRAME_PARAM), 375, 8);
		displayEditedFrameParam->caption = "e";
		addParam(displayEditedFrameParam);

		BlueBtn *displayPlayedFrameParam = theme::atCorner(createParam<BlueBtn>(Vec(), module, LIMONADE::DISPLAYPLAYEDFRAME_PARAM), 395, 8);
		displayPlayedFrameParam->caption = "p";
		addParam(displayPlayedFrameParam);

  	addParam(theme::atCorner(createParam<BidooGreenKnob>(Vec(), module, LIMONADE::INDEX_PARAM), 230.0f, 208.0f));   // the edited frame

		// ---- right: the five columns

		const theme::Pos col[5] = {theme::specific(289.156f, 0), theme::specific(324.562f, 0), theme::specific(359.094f, 0), theme::specific(394.062f, 0), theme::specific(429.375f, 0)};   // the lines and boxes
		const theme::Pos knobRow = theme::specificCorner(0, 219, theme::kBlueKnobSize);
		const theme::Pos cvRow = theme::specific(0, theme::row(1));   // the CV jacks and SYNC (1.15 px lower than before)
		const theme::Pos ioRow = theme::specific(0, theme::row(0));   // IN and OUT (0.15 px lower)
		const theme::Size kCKSSSize = {14.f, 20.64111f};   // CKSS
		addParam(theme::param<BidooBlueSnapKnob>(theme::colRow(col[0], knobRow), module, LIMONADE::UNISSON_PARAM));
		addParam(theme::param<BidooBlueTrimpot>(theme::colRow(col[0], theme::specificCorner(0, 262, theme::kTrimpotSize)), module, LIMONADE::UNISSONRANGE_PARAM));
		addParam(theme::param<BidooBlueKnob>(theme::colRow(col[1], knobRow), module, LIMONADE::FREQ_PARAM));
		addParam(theme::param<BidooBlueKnob>(theme::colRow(col[2], knobRow), module, LIMONADE::FINE_PARAM));
		addParam(theme::param<BidooBlueKnob>(theme::colRow(col[3], knobRow), module, LIMONADE::FM_PARAM));
		addParam(theme::param<BidooRedKnob>(theme::colRow(col[4], knobRow), module, LIMONADE::WTINDEX_PARAM));
		addParam(theme::param<BidooBlueTrimpot>(theme::colRow(col[4], theme::specificCorner(0, 257, theme::kTrimpotSize)), module, LIMONADE::WTINDEXATT_PARAM));

		// the sync mode switch between H and S, under SYNC on FINE's column (0.09 px right); its tiny CV jack on its row in
		// FREQ's column, on the line to the switch (0.06 px right, 0.18 px higher). SWITCH in limonade.py
		const theme::Pos syncMode = theme::colRow(col[2], theme::specificCorner(352, 327, kCKSSSize));
		addParam(theme::param<CKSS>(syncMode, module, LIMONADE::SYNC_PARAM));
		addInput(theme::input<TinyPJ301MPort>(theme::colRow(col[1], syncMode), module, LIMONADE::SYNCMODE_INPUT));


		RedBtn *btnRecWt = theme::atCorner(createParam<RedBtn>(Vec(), module, LIMONADE::RECWT_PARAM), 254.0f, 320);
		btnRecWt->caption = "≈";
		addParam(btnRecWt);

  	addChild(theme::atCorner(createLight<SmallLight<RedLight>>(Vec(), module, LIMONADE::RECWT_LIGHT), 244.0f, 325));

		RedBtn *btnRecFrame = theme::atCorner(createParam<RedBtn>(Vec(), module, LIMONADE::RECFRAME_PARAM), 254.0f, 340);
		btnRecFrame->caption = "~";
		addParam(btnRecFrame);

  	addChild(theme::atCorner(createLight<SmallLight<RedLight>>(Vec(), module, LIMONADE::RECFRAME_LIGHT), 244.0f, 345));

		addInput(theme::input<PJ301MPort>(theme::colRow(col[0], cvRow), module, LIMONADE::UNISSONRANGE_INPUT));
		addInput(theme::input<PJ301MPort>(theme::colRow(col[1], cvRow), module, LIMONADE::PITCH_INPUT));
		addInput(theme::input<PJ301MPort>(theme::colRow(col[2], cvRow), module, LIMONADE::SYNC_INPUT));
		addInput(theme::input<PJ301MPort>(theme::colRow(col[3], cvRow), module, LIMONADE::FM_INPUT));
		addInput(theme::input<PJ301MPort>(theme::colRow(col[4], cvRow), module, LIMONADE::WTINDEX_INPUT));

		addInput(theme::input<PJ301MPort>(theme::colRow(col[0], ioRow), module, LIMONADE::IN));
		addOutput(theme::output<PJ301MPort>(theme::colRow(col[4], ioRow), module, LIMONADE::OUT));
  }

	void appendContextMenu(Menu *menu) override {
		BidooWidget::appendContextMenu(menu);
		LIMONADE *m = dynamic_cast<LIMONADE*>(this->module);
		// no module in the library browser
		if (!m)
			return;
		menu->addChild(new MenuSeparator());
		moduleDisplayModeItem *modeItem = new moduleDisplayModeItem;
		modeItem->text = "Wavetable display: ";
		modeItem->rightText = (m->displayMode == 0) ? "ON✔ OFF" : "ON  OFF✔";
		modeItem->module = m;
		menu->addChild(modeItem);
		moduleDisplayEditedFrameItem *editedFrameItem = new moduleDisplayEditedFrameItem;
		editedFrameItem->text = "Edited frame display: ";
		editedFrameItem->rightText = (m->displayEditedFrame == 0) ? "ON✔ OFF" : "ON  OFF✔";
		editedFrameItem->module = m;
		menu->addChild(editedFrameItem);
		moduleDisplayPlayedFrameItem *playedFrameItem = new moduleDisplayPlayedFrameItem;
		playedFrameItem->text = "Played frame display: ";
		playedFrameItem->rightText = (m->displayPlayedFrame == 0) ? "ON✔ OFF" : "ON  OFF✔";
		playedFrameItem->module = m;
		menu->addChild(playedFrameItem);
		menu->addChild(createBoolMenuItem("High-quality anti-aliasing", "steady treble, clean sync",
			[=]() { return m->hqAntiAliasing.load(); },
			[=](bool on) { m->hqAntiAliasing = on; }));
		// the worker may hold the table through a long morph or FFT: don't wait for it, show the exports as busy
		size_t nFrames = 0, editedFrame = 0;
		bool busy = false;
		{
			std::unique_lock<std::mutex> lock(m->tableMutex, std::try_to_lock);
			busy = !lock.owns_lock();
			if (!busy) {
				nFrames = m->table.nFrames;
				editedFrame = m->table.frameAt(m->params[LIMONADE::INDEX_PARAM].getValue());
			}
		}
		menu->addChild(new MenuSeparator());
		menu->addChild(createMenuLabel("Export"));
		moduleSaveWavetableAsWavItem *saveWavetableAsWavItem = new moduleSaveWavetableAsWavItem;
		saveWavetableAsWavItem->text = "Wavetable (all frames) to WAV...";
		saveWavetableAsWavItem->rightText = busy ? "busy" : std::to_string(nFrames) + " x " + std::to_string(FS);
		saveWavetableAsWavItem->disabled = nFrames == 0;
		saveWavetableAsWavItem->module = m;
		menu->addChild(saveWavetableAsWavItem);
		moduleSaveFrameAsWavItem *saveFrameAsWavItem = new moduleSaveFrameAsWavItem;
		saveFrameAsWavItem->text = "Edited frame (single cycle) to WAV...";
		saveFrameAsWavItem->rightText = busy ? "busy" : nFrames ? "frame " + std::to_string(editedFrame + 1) + "/" + std::to_string(nFrames) : "";
		saveFrameAsWavItem->disabled = nFrames == 0;
		saveFrameAsWavItem->module = m;
		menu->addChild(saveFrameAsWavItem);
		moduleSaveWavetableAsPngItem *saveWavetableAsPngItem = new moduleSaveWavetableAsPngItem;
		saveWavetableAsPngItem->text = "Wavetable to PNG image...";
		saveWavetableAsPngItem->rightText = busy ? "busy" : "8-bit";
		saveWavetableAsPngItem->disabled = nFrames == 0;
		saveWavetableAsPngItem->module = m;
		menu->addChild(saveWavetableAsPngItem);
	}

	void onPathDrop(const PathDropEvent& e) override {
		Widget::onPathDrop(e);
		LIMONADE *module = dynamic_cast<LIMONADE*>(this->module);
		if (!module || e.paths.empty())
			return;
		if (rack::string::lowercase(rack::system::getExtension(e.paths[0])) == ".png")
			module->loadPNG(e.paths[0]);
		else
			module->loadSample(e.paths[0]);
	}
};

Model *modelLIMONADE = createModel<LIMONADE, LIMONADEWidget>("liMonADe");
