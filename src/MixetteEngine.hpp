#pragma once
// mIXeTTe's audio engine: a 16-track stereo DJ mixer with one filter per track and one on the main bus.
// No Rack here, so the engine is tested alone (tools/tests/mixette_engine_test.cpp). The filters are bidoo-dsp's.
//
// Levels inside the engine: 1.0 is 5 V. The frame's fields are volts.
#include <memory>

namespace mixette {

constexpr int kTracks = 16;
constexpr int kAux = 3;
constexpr int kTypes = 8;
constexpr int kBlock = 16; // samples between two control() calls

enum FilterType { kDj12 = 0, kDj24, kLadder, kBand, kPhaser, kComb, kVowel, kScream };

const char* typeCode(int type); // four letters, for a track's screen cell
const char* typeName(int type); // for the menus and the master screen

// The tracks' compressor (bidoo-dsp's CharacterCompressor), one setting for the 16 of them.
enum CompCharacter { kCompVca = 0, kCompFet, kCompOpto, kCompVariMu, kCompCharacters };
enum CompTimes { kCompFast = 0, kCompMedium, kCompSlow, kCompTimesCount };
const char* compCharacterName(int character);
const char* compTimesName(int times);

// What the panel asks for, read once per block.
struct Controls {
	float level[kTracks] = {};     // fader times LEVELS CV, 0..1
	float filter[kTracks] = {};    // knob plus FILTERS CV, -1..1; 0 leaves the signal intact
	float pan[kTracks] = {};       // knob plus PANS CV, -1 (left)..1 (right); 0 leaves the track as it comes in
	float comp[kTracks] = {};      // COMP, 0..1; 0 leaves the track as it comes in and the compressor does not run
	int type[kTracks] = {};
	float aux[kTracks][kAux] = {}; // 0..1
	int assign[kTracks] = {};      // 0 = A, 1 = THRU, 2 = B
	bool mute[kTracks] = {};       // the button: waits for the clock when sync is on
	bool muteGate[kTracks] = {};   // MUTES CV: at once
	bool cue[kTracks] = {};
	bool connected[kTracks] = {};
	bool stereo[kTracks] = {};     // the R jack is patched
	bool pre[kAux] = {};           // the bus takes its sends before the fader
	float ret[kAux] = {1.f, 1.f, 1.f};
	float masterFilter = 0.f;
	int masterType = 0;
	float masterRes = 0.3f;
	float trackRes = 0.3f;
	float main = 0.7071f;
	float cueMix = 0.f;   // 0 = cue only, 1 = main only
	float phones = 0.7071f;
	float curve = 0.f;    // 0 = smooth blend, 1 = cut
	float xfade = 0.5f;   // 0 = A, 1 = B
	bool sync = false;    // SYNC is lit and CLOCK is patched
	bool tick = false;    // a clock edge came since the last control()
	bool cueSolo = false;
	bool splitCue = false;
	bool softLimit = true;
	bool ladderHigh = false; // the ladder's core at twice its usual factor, for twice its cost
	int compCharacter = kCompVca;
	int compTimes = kCompMedium;
	bool compAutoGain = true; // each compressor's makeup, set by its knob alone; off: unity, the track only falls
};

// One sample, in volts.
struct Frame {
	float in[kTracks][2];
	float ret[kAux][2];
	float main[2];
	float phones[2];
	float send[kAux][2];
};

class Engine {
public:
	Engine();
	~Engine();
	// Allocates (the comb's delay lines): call it from the constructor or on a sample-rate change, never per sample.
	void prepare(double sampleRate);
	void reset();
	// Every kBlock samples, before the block's first process().
	void control(const Controls& c);
	void process(Frame& f);

	// Read by the panel. Volts, peak with a fall.
	float trackMeter[kTracks] = {};
	float mainMeter[2] = {};
	// The gain reduction of each track's compressor now, in dB (0 or more).
	float trackGr[kTracks] = {};
	// What runs now: differs from the buttons while a change waits for the clock.
	bool effMute[kTracks] = {};
	bool effCue[kTracks] = {};
	int effAssign[kTracks] = {};

	// The drawn curve of a filter (an analog sketch of it, for the screen only), in dB.
	static float responseDb(int type, float knob, float res, float hz);
	// True when the knob is in the centre zone, where the signal is intact.
	static bool neutral(float knob);
	// The crossfader's law: the gains of the A and B sides at a position (0 = A, 1 = B) for a CURVE (0 = blend,
	// 1 = cut). The panel draws them in the crossfader's slot.
	static void crossfaderGains(float xfade, float curve, float& a, float& b);

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

} // namespace mixette
