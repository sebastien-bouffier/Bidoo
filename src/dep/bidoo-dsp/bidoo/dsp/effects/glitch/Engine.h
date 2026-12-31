#pragma once

// The engine: clock, step-accurate block splitting, the history buffer, the slot chain and the
// master section. Mangle's, moved here unchanged; cOPIA (Bidoo VCV) runs it on a captured loop.
//
// Every audio block is cut at step boundaries (and into pieces of at most 32 samples, the control
// rate), so a block in the pattern starts on its step whatever the host's buffer size. On each
// piece each slot gets one drive (0..1), Turnado's knob: from the pattern's gesture blocks, or from
// the live knob when a hand (or a controller, or automation) is on it. The drive moves the slot's
// parameters along their macro curves, the LFOs and the envelope follower are added on top, then
// the slots run in order, each one fading in and out over a few milliseconds.

#include "Slot.h"
#include "Effects.h"
#include "Pattern.h"
#include "Macros.h"
#include "../../core/Math.h"
#include "../../core/Smoothing.h"
#include "../../dynamics/HitDetector.h"
#include "../../synth/ModPolarity.h"
#include "../../synth/Envelope.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace bidoo::dsp::glitch
{
// ---------------------------------------------------------------------------------------------
// Where the host is (or nothing: the engine runs its own clock).
struct HostPosition
{
    bool valid = false, playing = false;
    double ppq = 0.0, bpm = 120.0;
};

// A note of the host's MIDI that plays a scene (the processor keeps the knobs' keys and CCs).
struct NoteEvent
{
    int pos, note;
    bool on;
};

// The global modulation sources, the same for every slot.
struct GlobalSettings
{
    float scAttackMs = 5.0f, scReleaseMs = 150.0f, scDepth = 0.5f;   // sidechain envelope (the input without a sidechain)
    double randomBeats = 0.5;                                        // seeded random: a new value every...
    float randomSmooth = 0.0f, randomDepth = 0.5f;                   // ...glided over this part of it
    int stepMode = 0;                                                // step index over the pattern, the bar or the beat
    float stepDepth = 0.5f;
    // Hits (F-1545): attacks of the side chain (the input without one) start a pulse, one in `hitDivider` of
    // them; attacks of the input anchor Repeat's and Slicer's slices (hitAnchor). Off by default (cOPIA).
    bool hits = false;                                               // the detectors run
    float hitThresholdDb = -30.0f;                                   // the band's level an attack must reach
    int hitBand = 0;                                                 // HitDetector::Band: full, low, mid, high
    float hitHoldMs = 50.0f;                                         // dead time after a hit
    int hitDivider = 1;                                              // one hit in n counts (the first one does)
    float hitReleaseMs = 150.0f, hitDepth = 0.5f;                    // the pulse's fall, its depth
    bool hitAnchor = false;                                          // a slice whose attack began early starts on it
    // F-1886: 0 the pattern follows the clock; n: each hit counted plays the pattern's next n steps, then it
    // rests (no block) until the next one; a hit before the n steps are over starts the next n at once.
    int hitSteps = 0;
};

struct EngineSettings
{
    SlotSettings slots[kNumSlots];
    bool laneOn[kNumSlots] {}; // the effect, mute and solo applied
    float weight[kNumSlots] {}; // the Chance lane's odds for each slot
    int trigger = 0;            // what a scene note does: 0 Host (the scene only), 1 Gate, 2 Latch
    bool gated = false;         // Gate and Latch modes: the pattern runs only while a note has it open
    double quantizeBeats = 0.0; // the grid a scene note waits for (0: at once)
    bool sceneLock = false;     // notes leave the scene alone (they still start and stop)
    // Scene chaining (F-1546): after followAfter passes of the pattern in this scene (the pass it was entered in
    // counts as the first), the engine switches to followTo, or to one scene drawn from followDraw (a mask of the
    // 128 scenes, a seeded draw per pass: the same on every playback) when followTo is -1. 0 passes: no chaining
    // (cOPIA's default). sceneSerial changes with every switch: a new count starts.
    int followAfter = 0, followTo = -1;
    uint32_t followDraw[4] {};
    uint32_t sceneSerial = 0;
    Pattern* record = nullptr;  // REC: the knobs in control write their moves into this pattern
    bool keepGestures = false;    // CAPTURE (F-1544): the knobs' moves of the last steps are kept, REC armed or not
    bool gesturesIgnored = false; // and these steps' are not (the host modulates a knob, the morph plays another pattern)
    int order[kNumSlots] { 0, 1, 2, 3, 4, 5, 6, 7 }; // the slots, in the order the signal goes through them
    bool dynamicFlow = false;   // the slot started last goes first (Turnado's dynamic signal flow)
    GlobalSettings global;
    int law = 0, seed = 1;
    bool internalClock = false;
    double tempo = 120.0;
    int beats = 4, divisions = 4;
    double swing = 0.5;         // 0.5 straight .. 0.75: the second step of each pair starts late
    bool fill = false;          // FILL: the blocks set to FILL play, those set to NOT FILL rest
    float masterMix = 1.0f, masterPan = 0.0f, masterGain = 1.0f;
    // A second history the capture effects of some slots read instead of the engine's own (cOPIA: the
    // engine runs on a captured loop, and a LIVE slot stutters the live input). The caller writes it
    // in step with the engine: as many samples, from the same moment, before each process() call, so
    // the engine's counter addresses both. Null (Mangle): every slot reads the engine's history.
    const History* liveHistory = nullptr;
    bool liveSource[kNumSlots] {};
};

class Engine
{
public:
    static constexpr int kChunk = 2048;
    bool display = true;     // setDisplay
    float shownStep = -1.0f; // the play head at the end of the last chunk, for playStep

    // maxBlock: the host's block size (a mono input's second side is that long)
    void prepare (double sampleRate, int maxBlock = kChunk)
    {
        sampleRate = safeSampleRate (sampleRate); // (F-1096)
        sr = sampleRate;
        lastBpm = 120.0;
        nextPpq = 0.0;
        sideAttMs = sideRelMs = std::numeric_limits<float>::quiet_NaN(); // NaN: no value equals it, so the first use works them out
        monoRight.assign ((size_t) jmax (1, maxBlock), 0.0f);
        pendingScene = -1;
        pendingStart = pendingStop = pendingDue = pendingFollow = false;
        followRunning = followEntered = false;
        followLeft.store (-1);
        followNext.store (-1);
        activeNote = -1;
        open = false; // patternStart stays: only a start sets it
        history.prepare (sampleRate, 12.0, 2); // half- and quarter-rate copies for readFast
        for (int s = 0; s < kNumSlots; ++s)
        {
            slots[s].prepare (sampleRate, s);
            slots[s].globals = globalMods;
            slots[s].globalScales = globalScales;
            slots[s].noteTime = &noteTime;
            slots[s].hitTime = &hitTime;
        }
        hitsIn.prepare (sampleRate);
        hitsSide.prepare (sampleRate);
        hitTime = -1;
        hitIndex = seenHits = 0;
        hitsFromSide = false;
        scEnv = randomValue = 0.0f;
        flowWasDynamic = false;
        lastGlobalControl = 0;
        noteTime = -1;
        numNotesDue = 0;
        for (auto& g : globalMods)
            g = 0.0f;
        for (auto& g : globalScales)
            g = 0.0f;
        intClock.reset();
        lastStep = -1;
        hitChunk = -1;
        chunkHit = -1;
        chunkAt = -1;
        chunkBase = chunkRate = 0.0;
        heldStep = 0;
        chosen = -1;
        for (auto& w : laneWasOn)
            w = false;
        for (auto& d : delayed)
            d = false;
        for (auto& b : blocks)
            b = {};
        for (auto& rec : recording)
            rec = {};
        gestures.written.store (0, std::memory_order_release);
        limiterGain = 1.0f;
        limiterRelease = 1.0f - std::exp (-1.0f / (float) (0.12 * sampleRate));
        {
            // eight slots' latencies in a row. A spectral-kit one is size + hop, the size growing with the rate
            // (SpectralFx: 1024 to 50 kHz, 2048 to 100 kHz, 4096 above): 0.3 s is enough except just above a step,
            // where eight of them last longer (at 50.1 kHz 0.41 s).
            const int fftSize = sampleRate <= 12800.0 ? 256 : sampleRate <= 25600.0 ? 512 : sampleRate <= 50000.0 ? 1024
                              : sampleRate <= 100000.0 ? 2048 : 4096;
            masterDry.prepare (sampleRate, std::max (0.3, 8.0 * (double) (fftSize + fftSize / 4) / sampleRate));
        }
        masterLatency = masterFrom = masterFadeLeft = 0;
        for (auto* g : { &mDry, &mWet, &mPanL, &mPanR })
            g->prepare (sampleRate);
        playStep.store (-1.0f);
        shownStep = -1.0f;
        clearLive();
    }

    // A host's reset (CLAP reset, a VST3 stop): every slot, the history, the internal clock and the
    // pattern's place back to silence, as after prepare; the scene notes waiting are dropped. Audio
    // thread: allocates nothing; the history forgets at once and zeroes its memory over the next writes
    // (HistoryBuffer::clear: in one go it was 56 MB at 192 kHz, 5.8 ms, 17 blocks of 64 samples; now
    // 0.014 ms), and each slot's recover clears its effects' state.
    void reset()
    {
        pendingScene = -1;
        pendingStart = pendingStop = pendingDue = pendingFollow = false;
        followRunning = followEntered = false;
        followLeft.store (-1);
        followNext.store (-1);
        activeNote = -1;
        open = false;
        history.clear();
        for (auto& s : slots)
            s.reset();
        scEnv = randomValue = 0.0f;
        flowWasDynamic = false;
        lastGlobalControl = 0;
        noteTime = -1;
        numNotesDue = 0;
        hitsIn.reset();
        hitsSide.reset();
        hitTime = -1;
        hitIndex = seenHits = 0;
        hitsFromSide = false;
        for (auto& g : globalMods)
            g = 0.0f;
        for (auto& g : globalScales)
            g = 0.0f;
        intClock.reset();
        lastStep = -1;
        hitChunk = -1;
        chunkHit = -1;
        chunkAt = -1;
        chunkBase = chunkRate = 0.0;
        heldStep = 0;
        chosen = -1;
        for (auto& w : laneWasOn)
            w = false;
        for (auto& d : delayed)
            d = false;
        for (auto& b : blocks)
            b = {};
        for (auto& rec : recording)
            rec = {};
        gestures.written.store (0, std::memory_order_release);
        limiterGain = 1.0f;
        masterDry.clear();
        masterLatency = masterFrom = masterFadeLeft = 0;
        for (auto* g : { &mDry, &mWet, &mPanL, &mPanR })
            g->prepare (sr);
        playStep.store (-1.0f);
        shownStep = -1.0f;
        clearLive(); // nothing plays: no slot sounds, no play head on a Gate or drawn page (F-1893)
    }

    // In place on (l, r), any length. (scL, scR): the sidechain, or null (then the input).
    void process (float* l, float* r, int n, const HostPosition& hostIn, const EngineSettings& set, const Pattern& pattern,
                  const float* scL = nullptr, const float* scR = nullptr)
    {
        const HostPosition host = sanePosition (hostIn);
        const bool internal = set.internalClock || ! host.valid;
        const double bpm = tempoOf (internal, host, set);
        lastBpm = bpm;
        const double beatsPerSample = bpm / 60.0 / sr;
        const bool running = (internal || host.playing) && (! set.gated || open);
        playStart = set.gated ? patternStart : 0.0;

        // the internal clock counts samples at its tempo (a tempo change starts a new origin)
        if (internal)
            intClock.setTempo (bpm, sr);
        const double origin = internal ? intClock.origin() : host.ppq;
        const int64_t first = internal ? intClock.samples() : 0;

        for (int done = 0; done < n;)
        {
            const int len = jmin (kChunk, n - done);
            processChunk (l + done, r + done, len, origin, first + done, beatsPerSample, running, set, pattern,
                          scL != nullptr ? scL + done : nullptr, scR != nullptr ? scR + done : nullptr);
            done += len;
        }
        if (internal)
            intClock.advance (n);
        else
            nextPpq = origin + n * beatsPerSample; // where the host should be next: a non-finite position reads it (F-1096)
        if (display)
            publishDisplay();
    }

    // Whether an editor or panel reads the displays below (default true: cOPIA's panel is always there; Mangle
    // sets it from the kit's editorOpen () every block). False: nothing is published. Audio thread, before process.
    void setDisplay (bool on) noexcept { display = on; }

    const History& getHistory() const { return history; }

    // A note for the drawn envelopes triggered by notes, `pos` samples into the next block (in time order; at most
    // kMaxNotes waiting, a later one then takes the last place). Audio thread, before process / processBlock.
    void noteOn (int pos)
    {
        numNotesDue = jmin (numNotesDue + 1, kMaxNotes);
        notesDue[numNotesDue - 1] = history.getWritten() + jmax (0, pos);
    }

    // The play head position (beats) `i` samples into the next block, as process() will count it.
    double ppqAt (int i, const HostPosition& hostIn, const EngineSettings& set) const
    {
        const HostPosition host = sanePosition (hostIn);
        const bool internal = set.internalClock || ! host.valid;
        const double bpm = tempoOf (internal, host, set);
        if (! internal)
            return host.ppq + i * bpm / 60.0 / sr;
        return intClock.ppqAt (i, bpm, sr);
    }

    // The pattern starts again from its first step (a scene note in Gate and Latch modes).
    void restart()
    {
        lastStep = -1;
        hitChunk = -1; // Steps per hit: the next hit plays the pattern from its first step
        heldStep = 0;  // and the Step source waits on it
        for (auto& w : laneWasOn)
            w = false;
    }

    // Gate and Latch modes: a note has the pattern running.
    bool isOpen() const { return open; }
    // How late the chain's output is now, in samples (F-1010): what a dry path around the engine
    // (Mangle's bass bypass) waits for.
    int chainLatency() const { return masterLatency; }
    // The most chainLatency can ever report, in samples (the master's dry delay line): after prepare. A dry path
    // around the engine sizes its own delay from it, never from a second constant.
    int maxChainLatency() const { return masterDry.maxDelay(); }

    // Whether slot s's lane (its block, a Chance pick or the knob) had it playing at the end of the last block.
    bool isLaneOn (int s) const { return laneWasOn[s]; }

    // The host's block, scene notes included. The notes ask for a scene switch, a start or a stop,
    // due at the next step of the quantize grid (scheduleNotes); the block is cut where one is due.
    // r: null for a mono input (the engine runs on the one channel on both sides, then averages them).
    // `scenes` is the processor's side of a switch:
    //   const EngineSettings& settings()   this block's settings (as they are after a switch)
    //   const Pattern& pattern()           the pattern that plays
    //   bool switchTo (int scene)          the switch; false when the scenes' store is busy (try again
    //                                      on the next sample)
    //   void reread (int numSamples)       the settings again, for the rest of the block
    template <class Scenes>
    void processBlock (float* l, float* r, int n, const HostPosition& hostIn, const NoteEvent* notes, int numNotes,
                       const float* scL, const float* scR, Scenes& scenes)
    {
        const HostPosition host = sanePosition (hostIn);
        scheduleNotes (notes, numNotes, host, scenes.settings());
        scheduleFollow (host, scenes.settings());

        // mono: the engine runs on monoRight's length at most (a host may send more than it said)
        const int maxRun = r != nullptr ? n : (int) monoRight.size();
        const auto& first = scenes.settings();
        const double beatsPerSample = tempoOf (first.internalClock || ! host.valid, host, first) / 60.0 / sr;
        for (int done = 0; done < n;)
        {
            auto hostHere = host;
            hostHere.ppq = host.ppq + done * beatsPerSample;
            int end = n;
            if (pendingDue)
            {
                const double ppqHere = ppqAt (0, hostHere, scenes.settings()); // the engine's position now
                const double dueF = std::ceil ((pendingPpq - ppqHere) / beatsPerSample - 1.0e-6);
                const int due = (int) std::min (std::max (0.0, dueF), (double) (n - done)); // a NaN reads 0: no cast of it (F-1096)
                if (due == 0)
                {
                    // now: the scene, then the start or stop
                    if (pendingScene < 0 || scenes.switchTo (pendingScene))
                    {
                        const bool switched = pendingScene >= 0;
                        pendingScene = -1;
                        if (pendingStart)
                        {
                            open = true;
                            patternStart = pendingPpq;
                            restart();
                        }
                        if (pendingStop)
                            open = false;
                        pendingStart = pendingStop = pendingDue = pendingFollow = false;
                        scenes.reread (n - done);
                        if (switched)
                        {
                            followEntryLoop = passOf (hostHere, scenes.settings()); // the new scene's first pass
                            followEntered = true;
                        }
                    }
                    else
                    {
                        pendingPpq = ppqAt (1, hostHere, scenes.settings()); // the store is busy: try on the next sample
                    }
                }
                end = done + jmax (1, due);
            }
            end = jmin (end, done + maxRun);

            float* right = r != nullptr ? r + done : monoRight.data();
            if (r == nullptr)
                std::copy (l + done, l + end, right);
            process (l + done, right, end - done, hostHere, scenes.settings(), scenes.pattern(),
                     scL != nullptr ? scL + done : nullptr, scR != nullptr ? scR + done : nullptr);
            if (r == nullptr)
                for (int i = 0; i < end - done; ++i)
                    l[done + i] = 0.5f * (l[done + i] + right[i]);
            done = end;
        }
    }

    // For the editor: the step under the play head (fractional, -1 when stopped), which slots sound,
    // their drives and where their targets are.
    std::atomic<float> playStep { -1.0f };
    std::atomic<bool> sounding[kNumSlots] {};
    std::atomic<float> liveDrive[kNumSlots] {};
    std::atomic<float> liveTarget[kNumSlots][kNumTargets] {};
    std::atomic<float> liveMod[kNumSlots][kNumMods] {};      // each modulator now, natural range, per slot
    std::atomic<float> liveModScale[kNumSlots][kNumMods] {}; // and its depth
    std::atomic<float> liveLfoPhase[kNumSlots][2] {};     // the LFOs' position in their cycle, 0..1
    // -1 from the start, not 0: a page opened before the first block shows no play head (F-1893)
    static_assert (kNumSlots == 8, "one -1 per slot below");
    std::atomic<float> liveDrawnPos[kNumSlots] { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f }; // the drawn envelope's position, 0..1, -1 while not running
    std::atomic<int> liveGateStep[kNumSlots] { -1, -1, -1, -1, -1, -1, -1, -1 }; // the Gate's drawn step playing now, -1: none (F-1548)
    std::atomic<float> liveGlobal[kNumGlobalMods] {}; // the sidechain envelope, the random value, the step index, the hits pulse (0..1, -1..1, 0..1, 0..1)
    std::atomic<int> followLeft { -1 }; // scene chaining: the passes left before the switch, this one included (-1: none waits)
    std::atomic<int> followNext { -1 }; // and the scene it goes to

    // CAPTURE (F-1544), from the editor's thread: the knobs' moves of the last `bars` bars played (EngineSettings::
    // keepGestures) written into `into` as REC would have written them, aligned to the grid of `beats` x `div` steps.
    // Steps a knob was not in control of are left alone; on a pattern shorter than the window, a later pass writes
    // over an earlier one. Moves played on another grid (the length or the steps per beat changed since) are not
    // written. Returns the steps written. The audio thread may go on writing meanwhile: the reader keeps clear
    // of the entries it may be overwriting, and every field is an atomic.
    int capture (Pattern& into, int beats, int div, int bars) const
    {
        const int steps = jmin (Pattern::kMaxSteps, beats * div);
        const uint32_t w = gestures.written.load (std::memory_order_acquire);
        const uint32_t window = (uint32_t) jmax (0, bars) * 4u * (uint32_t) jmax (1, div);
        const uint32_t avail = std::min ({ w, (uint32_t) (GestureRing::kSize - GestureRing::kSlack), window });
        constexpr auto rlx = std::memory_order_relaxed;
        // back from the newest entry while the grid is the one asked for
        uint32_t n = 0;
        while (n < avail)
        {
            const auto& e = gestures.entries[(w - 1 - n) % GestureRing::kSize];
            const int step = e.step.load (rlx);
            if (step < 0 || step >= steps || e.steps.load (rlx) != steps || e.div.load (rlx) != div)
                break;
            ++n;
        }
        // then forward, oldest first, through REC's own rule
        Recording r[kNumSlots];
        int count = 0;
        for (uint32_t i = n; i > 0; --i)
        {
            const auto& e = gestures.entries[(w - i) % GestureRing::kSize];
            const int step = e.step.load (rlx);
            for (int s = 0; s < kNumSlots; ++s)
            {
                const float knob = e.knob[s].load (rlx);
                if (knob < 0.0f)
                    r[s] = {}; // not in control: the step is left as it is
                else
                {
                    recordInto (into, r[s], s, step, knob);
                    ++count;
                }
            }
        }
        return count;
    }

private:
    // The tempo, 20..999 BPM: a NaN tempo is ignored, the last one holds (F-1096).
    double tempoOf (bool internal, const HostPosition& host, const EngineSettings& set) const
    {
        const double raw = internal ? set.tempo : host.bpm;
        return jlimit (20.0, 999.0, raw == raw ? raw : lastBpm);
    }

    // The host's position with a NaN read as where it should be by now, and within a billion beats (F-1096).
    HostPosition sanePosition (HostPosition h) const
    {
        if (h.ppq != h.ppq)
            h.ppq = nextPpq;
        h.ppq = std::min (std::max (-1.0e9, h.ppq), 1.0e9);
        return h;
    }

    // What the notes ask for, due at the next step of the quantize grid. In Host mode a note switches
    // the scene under the host's play head; in Gate mode it also starts the pattern from its first step
    // and stops it on release; in Latch mode it starts it, and the same note again stops it.
    void scheduleNotes (const NoteEvent* notes, int numNotes, const HostPosition& host, const EngineSettings& set)
    {
        const int mode = set.trigger;
        const double grid = set.quantizeBeats;
        const bool running = set.internalClock || ! host.valid || host.playing;
        for (int i = 0; i < numNotes; ++i)
        {
            const auto& e = notes[i];
            const double at = ppqAt (e.pos, host, set);
            const double due = grid > 0.0 && running ? std::ceil (at / grid - 1.0e-9) * grid : at;
            if (pendingFollow && (e.on || (mode == 1 && e.note == activeNote)))
            {
                pendingScene = -1; // a note wins over the chain's switch (and its switch starts a new count)
                pendingDue = pendingFollow = false;
            }
            if (e.on)
            {
                if (mode == 2 && open && e.note == activeNote && ! pendingStart)
                {
                    pendingStop = true; // Latch: the same note again
                    pendingScene = -1;
                }
                else
                {
                    pendingScene = set.sceneLock ? -1 : e.note;
                    pendingStart = mode != 0;
                    pendingStop = false;
                    activeNote = e.note;
                }
                pendingPpq = due;
                pendingDue = true;
            }
            else if (mode == 1 && e.note == activeNote)
            {
                // Gate: the release stops at once (and drops a start still waiting)
                pendingStart = false;
                pendingStop = true;
                pendingPpq = at;
                pendingDue = true;
                activeNote = -1;
            }
        }
    }

    // Scene chaining (F-1546): the switch at the start of the pass that follows followAfter passes in the scene (the
    // pass it was entered in counts as the first), through the notes' waiting switch (a note's own switch, start or
    // stop wins). Every new pass counts, a host's loop back, a jump or a Gate / Latch restart included (as one
    // pass), so a host loop of four passes chained A, A, B, B plays A, A, B, B again; the count starts again on every
    // switch and when play starts. Called at each block's start, before its notes are played.
    void scheduleFollow (const HostPosition& host, const EngineSettings& set)
    {
        const bool internal = set.internalClock || ! host.valid;
        const bool running = (internal || host.playing) && (! set.gated || open);
        const double start = set.gated ? patternStart : 0.0;
        const double passLength = (double) jmax (1, set.beats);
        const int64_t loop = passOf (host, set);
        bool newPass = false;
        if (! followRunning || set.sceneSerial != followSerial)
        {
            // from the pass the engine switched in, when it did (the store's serial tells it at the next block)
            followLoop = followEntered ? followEntryLoop : loop;
            followCount = 1;
            followSerial = set.sceneSerial;
            dropFollow();
        }
        followEntered = false;
        if (loop != followLoop)
        {
            followLoop = loop;
            followCount = jmin (followCount + 1, 1 << 20);
            newPass = true;
        }
        followRunning = running;
        const bool draw = (set.followDraw[0] | set.followDraw[1] | set.followDraw[2] | set.followDraw[3]) != 0;
        if (! running || set.followAfter <= 0 || set.sceneLock || (set.followTo < 0 && ! draw))
        {
            dropFollow();
            followLeft.store (-1, std::memory_order_relaxed);
            followNext.store (-1, std::memory_order_relaxed);
            return;
        }
        if (pendingDue && ! pendingFollow)
            return; // a note's switch, start or stop waits
        // the pass it switches on: this one when it has just begun past the count (or such a switch still waits for
        // the store), else the next one at the soonest (a count shortened during a pass waits for the pass's end)
        int64_t at = loop + 1 + std::max (0, set.followAfter - followCount);
        if (followCount > set.followAfter && (newPass || (pendingFollow && followAt == loop)))
            at = loop;
        if (! pendingFollow || at != followAt)
        {
            pendingScene = set.followTo >= 0 ? set.followTo : drawScene (set, at);
            pendingStart = pendingStop = false;
            pendingPpq = start + (double) at * passLength; // this pass's start is behind: due on the block's first sample
            pendingDue = pendingFollow = true;
            followAt = at;
        }
        followLeft.store ((int) std::min<int64_t> (std::max<int64_t> (followAt - loop, 0), 1 << 20), std::memory_order_relaxed);
        followNext.store (pendingScene, std::memory_order_relaxed);
    }

    // The pass (of the scene's beats) the engine is in at the start of `host`'s block.
    int64_t passOf (const HostPosition& host, const EngineSettings& set) const
    {
        const double start = set.gated ? patternStart : 0.0;
        const double pass = std::floor ((ppqAt (0, host, set) - start) / (double) jmax (1, set.beats) + 1.0e-9);
        return (int64_t) std::min (std::max (-1.0e12, pass), 1.0e12); // a NaN reads -1e12: no cast of it
    }

    void dropFollow()
    {
        if (! pendingFollow)
            return;
        pendingScene = -1;
        pendingDue = pendingFollow = false;
    }

    // One of followDraw's scenes, by a seeded draw for the pass it starts on.
    static int drawScene (const EngineSettings& set, int64_t pass)
    {
        int count = 0;
        for (int i = 0; i < 128; ++i)
            count += (int) ((set.followDraw[i >> 5] >> (i & 31)) & 1u);
        float u = 0.0f, v = 0.0f;
        draw2 (set.seed, 950, pass, u, v);
        int k = jmin (count - 1, (int) (u * (float) count));
        for (int i = 0; i < 128; ++i)
            if (((set.followDraw[i >> 5] >> (i & 31)) & 1u) != 0 && k-- == 0)
                return i;
        return -1;
    }

    // The notes reached by now: the last one is the drawn envelopes' start.
    void takeNotes (int64_t now)
    {
        int taken = 0;
        while (taken < numNotesDue && notesDue[taken] <= now)
            noteTime = notesDue[taken++];
        if (taken > 0)
        {
            std::copy (notesDue + taken, notesDue + numNotesDue, notesDue);
            numNotesDue -= taken;
        }
    }
    static constexpr int kMaxNotes = 64;
    int64_t notesDue[kMaxNotes] {}, noteTime = -1;
    int numNotesDue = 0;

    struct BlockState
    {
        bool on = false, start = false;
        int first = 0, length = 1;
        float level = 1.0f;
        Shape shape = Shape::Hold;
        int ratchets = 1;
        float offset = 0.0f; // its late start, in steps
        bool locked = false;
        float lock[kLockValues] {};
    };

    // A knob's moves being written into its lane (REC): the run of steps it has held up so far.
    struct Recording
    {
        int first = -1, last = -1;
        float start = 0.0f, peak = 0.0f;
    };

    // CAPTURE's memory (F-1544): one entry per step played, the knobs in control at its start, four bars at eight
    // steps a beat and room for the writer. Fixed, filled by the audio thread (no allocation, no lock), read by capture.
    struct GestureRing
    {
        static constexpr int kSize = Pattern::kMaxSteps + 16;
        static constexpr int kSlack = 16;      // the newest entries a reader may meet being written are not read
        struct Entry
        {
            std::atomic<int> step { -1 };      // the step started
            std::atomic<int> steps { 0 };      // the pattern's length then, in steps
            std::atomic<int> div { 0 };        // and its steps per beat
            std::atomic<float> knob[kNumSlots] {}; // each knob at the step's start, -1: not in control
        };
        Entry entries[kSize];
        std::atomic<uint32_t> written { 0 };   // entries written so far (the next one goes at written % kSize)
    };

    // The step that starts goes into CAPTURE's memory (written last, once the entry is whole).
    void keepGesture (const EngineSettings& set, int step, int steps, int div)
    {
        constexpr auto rlx = std::memory_order_relaxed;
        const uint32_t w = gestures.written.load (rlx);
        auto& e = gestures.entries[w % GestureRing::kSize];
        e.step.store (step, rlx);
        e.steps.store (steps, rlx);
        e.div.store (div, rlx);
        for (int s = 0; s < kNumSlots; ++s)
            e.knob[s].store (! set.gesturesIgnored && set.slots[s].knobInControl && set.laneOn[s] ? set.slots[s].knob : -1.0f, rlx);
        gestures.written.store (w + 1, std::memory_order_release);
    }

    void processChunk (float* l, float* r, int n, double origin, int64_t offset, double beatsPerSample, bool running,
                       const EngineSettings& set, const Pattern& pattern, const float* scL, const float* scR)
    {
        // a NaN or an infinity in comes in as silence (the processor's own guard, if any, makes this a no-op)
        {
            float* ch[2] = { l, r };
            bidoo::dsp::zeroNonFinite (ch, 2, n);
        }
        std::copy (l, l + n, dryL);
        std::copy (r, r + n, dryR);
        if (set.dynamicFlow != flowWasDynamic)
        {
            // dynamic flow from the fixed order, as it is now
            std::copy (set.order, set.order + kNumSlots, flow);
            flowWasDynamic = set.dynamicFlow;
        }
        sideConnected = scL != nullptr || scR != nullptr; // the Hits source's detector
        const float* sideL = scL != nullptr ? scL : dryL; // no sidechain: the input
        const float* sideR = scR != nullptr ? scR : dryR;
        // the sidechain is the caller's (const): a copy with the bad samples silent, only when it has any
        if (scL != nullptr && ! blockIsFinite (scL, n))
        {
            std::copy (scL, scL + n, sideSafeL);
            float* ch[1] = { sideSafeL };
            bidoo::dsp::zeroNonFinite (ch, 1, n);
            sideL = sideSafeL;
        }
        if (scR != nullptr && ! blockIsFinite (scR, n))
        {
            std::copy (scR, scR + n, sideSafeR);
            float* ch[1] = { sideSafeR };
            bidoo::dsp::zeroNonFinite (ch, 1, n);
            sideR = sideSafeR;
        }

        const int beats = set.beats, div = set.divisions;
        const int steps = jmin (Pattern::kMaxSteps, beats * div);
        const double samplesPerBeat = 1.0 / beatsPerSample;
        const bool byHits = running && set.global.hits && set.global.hitSteps > 0; // Steps per hit (F-1886)

        for (int i = 0; i < n;)
        {
            const Clock c { history.getWritten(), origin, offset + i, beatsPerSample, samplesPerBeat, beats, playStart };
            // Steps per hit (F-1886): the hits counted at the control points (the same at every buffer size) start
            // the chunks; the pattern's place is the time since the chunk's hit, and it rests once its steps played
            bool newChunk = false, resting = false;
            int inChunk = 0;
            double rawF = c.posAt (0) * div;                               // straight
            if (byHits)
            {
                const double rate = beatsPerSample * div; // raw steps a sample
                if (c.counter % kControl == 0)
                {
                    countHits (set.global);
                    if (hitTime >= 0 && hitTime != chunkHit)
                    {
                        chunkHit = hitTime;
                        ++hitChunk;
                        newChunk = true;
                        chunkAt = hitTime;
                        chunkBase = 0.0;
                        chunkRate = rate;
                    }
                }
                if (hitChunk >= 0 && rate != chunkRate)
                {
                    // a change of tempo in mid-chunk: the chunk goes on from where it is, at the new tempo
                    chunkBase += (double) jmax ((int64_t) 0, c.counter - chunkAt) * chunkRate;
                    chunkAt = c.counter;
                    chunkRate = rate;
                }
                const double at = hitPlace (c.counter, steps, set.swing, set.global.hitSteps, inChunk);
                resting = at < 0.0;
                if (! resting)
                    rawF = at;
            }
            else
            {
                hitChunk = -1; // from the next hit when it is on again
                chunkHit = hitTime;
                heldStep = 0;
            }
            const double stepF = swungStepAt (rawF, set.swing, steps);     // swung (the same at 50 %)
            const int step = resting ? jlimit (0, steps - 1, heldStep)      // resting: the Step source holds
                                     : jlimit (0, steps - 1, (int) std::floor (stepF + 1.0e-9));
            const double toNext = resting ? (double) n : (swungStepStart (step + 1, set.swing, steps) - rawF) / div * samplesPerBeat;
            const int toControl = kControl - (int) (c.counter % kControl);
            int len = (int) std::min (std::max (1.0, std::ceil (toNext - 1.0e-6)), (double) jmin (toControl, n - i)); // clamped before the cast (F-1096)

            const int stepKey = resting ? kResting : step;
            const bool stepChanged = ! running || stepKey != lastStep || newChunk;
            const bool control = c.counter % kControl == 0 || stepChanged;
            if (control)
                updateGlobals (set, c, step, steps, div);
            takeNotes (c.counter);
            if (stepChanged)
            {
                if (set.keepGestures && running && ! resting)
                    keepGesture (set, step, steps, div);
                // REC: the knobs in control write the step they start
                if (set.record != nullptr && running && ! resting)
                    for (int s = 0; s < kNumSlots; ++s)
                    {
                        if (set.slots[s].knobInControl && set.laneOn[s])
                            recordStep (*set.record, s, step, set.slots[s].knob);
                        else
                            recording[s] = {};
                    }
                // the blocks under the play head, read again when the step changes
                const auto loop = (int64_t) std::floor ((c.ppqAt (0) - c.patternStart) / beats + 1.0e-9);
                if (lastStep == -1 || loop < lastLoop) // not a rest's end (kResting): Steps per hit keeps the pass
                    firstLoop = loop; // play started, or the host jumped back: a first pass again
                lastLoop = loop;
                if (byHits)
                {
                    // the blocks cut to the chunk; its passes counted from the first hit (conditions, probabilities)
                    const auto walked = hitChunk * set.global.hitSteps + inChunk;
                    const auto hitLoop = (int64_t) (walked / jmax (1, steps));
                    const int chunkFirst = jmax (0, step - inChunk);
                    for (int lane = 0; lane < Pattern::kLanes; ++lane)
                        readBlock (pattern, lane, step, steps, ! resting, hitLoop, set.seed, hitLoop == 0, set.fill, chunkFirst);
                    if (! resting)
                        heldStep = step;
                }
                else
                    for (int lane = 0; lane < Pattern::kLanes; ++lane)
                        readBlock (pattern, lane, step, steps, running, loop, set.seed, loop == firstLoop, set.fill);
                // a Chance block plays one slot, picked by weight when it starts
                auto& ch = blocks[Pattern::kChanceLane];
                if (ch.on && (ch.start || chosen < 0))
                    chosen = pickSlot (set, ch.first);
                if (! ch.on)
                    chosen = -1;
            }
            // a block starting late: the audio is cut where it starts (the same at every buffer size)
            for (const auto& b : blocks)
                if (b.on && b.offset > 0.0f)
                {
                    const double due = swungStepStart (b.first, set.swing, steps) + b.offset - rawF;
                    if (due > 1.0e-9)
                        len = jmin (len, (int) std::max (1.0, std::ceil (due / div * samplesPerBeat - 1.0e-6)));
                }
            for (int s = 0; s < kNumSlots; ++s)
            {
                const auto& ss = set.slots[s];
                const auto& own = blocks[s];
                // a slot's own block, or the Chance lane's when it picked this slot
                const auto& b = own.on || chosen != s ? own : blocks[Pattern::kChanceLane];

                bool on, start = false;
                float driveTarget;
                used[s] = &ss;
                if (ss.knobInControl)
                {
                    // the hand punches in over the pattern
                    on = set.laneOn[s] && ss.knob > Slot::kKnobThreshold;
                    driveTarget = ss.knob;
                }
                else
                {
                    // where the block is: straight, a share of its steps; swung or late, a share of its time
                    float t;
                    bool waiting = false;
                    if (b.on && (b.offset > 0.0f || set.swing > 0.5))
                    {
                        const double from = swungStepStart (b.first, set.swing, steps) + b.offset;
                        const double span = swungStepStart (b.first + b.length, set.swing, steps) - from;
                        waiting = rawF - from < -1.0e-9;
                        t = (float) jlimit (0.0, 1.0, (rawF - from) / jmax (1.0e-9, span));
                    }
                    else
                        t = (float) ((stepF - b.first) / b.length);
                    on = set.laneOn[s] && b.on && ! waiting;
                    if (b.on && b.offset > 0.0f)
                    {
                        // a late start: the block's start waits for its moment
                        if (stepChanged && b.start)
                            delayed[s] = true;
                        start = on && delayed[s];
                        if (on)
                            delayed[s] = false;
                    }
                    else
                    {
                        start = on && stepChanged && b.start;
                        delayed[s] = false;
                    }
                    driveTarget = b.on ? shapeValue (b.shape, b.level, t) : 0.0f;
                    if (on && b.ratchets > 1 && control)
                    {
                        // ratchets: the slot starts again on every equal part of the block (seen at
                        // the control points, so on the same sample whatever the buffer size)
                        const int sub = jlimit (0, b.ratchets - 1, (int) (t * (float) b.ratchets));
                        if (sub > 0 && (sub != ratchetSub[s] || b.first != ratchetFirst[s]))
                            start = true;
                        ratchetSub[s] = sub;
                        ratchetFirst[s] = b.first;
                    }
                    if (on && b.locked)
                    {
                        // a parameter lock: the block's own values instead of the knobs
                        locked[s] = ss;
                        for (int k = 0; k < kLockValues; ++k)
                            locked[s].base[k] = b.lock[k];
                        used[s] = &locked[s];
                    }
                }
                if (slots[s].setLane (on, start || ! laneWasOn[s], driveTarget, *used[s], c, set.seed) && set.dynamicFlow)
                {
                    // dynamic flow: this slot goes first
                    int at = 0;
                    while (at < kNumSlots - 1 && flow[at] != s)
                        ++at;
                    for (; at > 0; --at)
                        flow[at] = flow[at - 1];
                    flow[0] = s;
                }
                laneWasOn[s] = on;
            }
            lastStep = running ? stepKey : -1;

            history.write (l + i, r + i, len);
            if (set.global.hits)
            {
                // the input as it comes (the anchor's), and the side chain when there is one (the source's)
                hitsIn.set (set.global.hitThresholdDb, set.global.hitBand, set.global.hitHoldMs);
                hitsIn.process (l + i, r + i, len, c.counter);
                if (scL != nullptr || scR != nullptr)
                {
                    hitsSide.set (set.global.hitThresholdDb, set.global.hitBand, set.global.hitHoldMs);
                    hitsSide.process (sideL + i, sideR + i, len, c.counter);
                }
            }
            const HitDetector* anchor = set.global.hits && set.global.hitAnchor ? &hitsIn : nullptr;
            // the side chain follower, after the control point: the same at every buffer size. With no side chain it
            // hears the input the first slots hear: it runs with theirs
            bool sideDone = false;
            for (int position = 0; position < kNumSlots;)
            {
                const int s = set.dynamicFlow ? flow[position] : set.order[position];
                if (slots[s].isIdle())
                {
                    // the run of idle slots from here: the signal goes through them unchanged
                    int group[kNumSlots], count = 0;
                    float* envs[kBank];
                    float att[kBank], rel[kBank];
                    int at = position;
                    for (; at < kNumSlots && count < kNumSlots; ++at)
                    {
                        const int t = set.dynamicFlow ? flow[at] : set.order[at];
                        if (! slots[t].isIdle())
                            break;
                        group[count] = t;
                        envs[count] = &slots[t].envelope();
                        if (control)
                            slots[t].watchLevel (used[t]->drawn, c.counter); // before the followers run, as a playing slot
                        slots[t].followCoefs (*used[t], att[count], rel[count]);
                        ++count;
                    }
                    const bool withSide = position == 0 && scL == nullptr && scR == nullptr && count < kBank;
                    if (withSide)
                    {
                        envs[count] = &scEnv;
                        sideCoefs (set.global, att[count], rel[count]);
                    }
                    followBank (envs, att, rel, count + (withSide ? 1 : 0), l + i, r + i, len);
                    sideDone = sideDone || withSide;
                    if (position == 0 && ! withSide)
                    {
                        followSidechain (set.global, sideL + i, sideR + i, len);
                        sideDone = true;
                    }
                    for (int g = 0; g < count; ++g)
                        slots[group[g]].idleRest (*used[group[g]], l + i, r + i, len);
                    position = at;
                    continue;
                }
                if (! sideDone)
                {
                    followSidechain (set.global, sideL + i, sideR + i, len);
                    sideDone = true;
                }
                const History& source = set.liveHistory != nullptr && set.liveSource[s] ? *set.liveHistory : history;
                slots[s].setHitLog (&source == &history ? anchor : nullptr); // the input's attacks are this history's
                slots[s].process (*used[s], set.law, set.seed, source, c, l + i, r + i, len, control, sideL + i, sideR + i);
                ++position;
            }

            i += len;
        }

        // ---- master: mix with the input, pan, volume, safety limiter ----
        float dg, wg;
        lawGains (set.law, set.masterMix, dg, wg);
        mDry.set (dg);
        mWet.set (wg * set.masterGain);
        mPanL.set (jmin (1.0f, 1.0f - set.masterPan));
        mPanR.set (jmin (1.0f, 1.0f + set.masterPan));
        // The input mixed in comes as late as the chain's output (F-1010): the sum of the sounding
        // slots' latencies (a Spectral slot's 1024 samples), so a master mix under 100 % does not comb.
        // A change of it crossfades between the two taps (raised cosine), as a slot's own dry does.
        int chain = 0;
        for (const auto& s : slots)
            chain += s.soundingLatency();
        chain = jmin (chain, masterDry.maxDelay());
        if (chain != masterLatency)
        {
            masterFrom = masterLatency;
            masterFadeLeft = kMasterFade;
            masterLatency = chain;
        }
        constexpr float ceiling = 0.977f; // -0.2 dBFS
        const bool late = masterLatency > 0 || masterFadeLeft > 0; // else the dry as it is, kept in one copy
        if (! late)
            masterDry.pushBlock (dryL, dryR, n);
        for (int i = 0; i < n; ++i)
        {
            const float w = mWet.next(), d = mDry.next();
            float xl = dryL[i], xr = dryR[i];
            if (late)
                masterDry.push (xl, xr);
            if (masterLatency > 0)
                masterDry.read (masterLatency, xl, xr);
            if (masterFadeLeft > 0)
            {
                float ol, orr;
                masterDry.read (masterFrom, ol, orr);
                const float t = 0.5f - 0.5f * std::cos (Pi<float>::pi * (float) masterFadeLeft-- / (float) kMasterFade);
                xl += (ol - xl) * t;
                xr += (orr - xr) * t;
            }
            const float ol = (xl * d + l[i] * w) * mPanL.next();
            const float orr = (xr * d + r[i] * w) * mPanR.next();
            const float peak = jmax (std::abs (ol), std::abs (orr)) * limiterGain;
            if (peak > ceiling)
                limiterGain *= ceiling / peak;
            else
                limiterGain += limiterRelease * (1.0f - limiterGain);
            l[i] = ol * limiterGain;
            r[i] = orr * limiterGain;
        }
        // the slots' outputs are finite; only an overflow in the mix can get here (a huge finite input)
        if (! blockIsFinite (l, r, n))
        {
            float* ch[2] = { l, r };
            bidoo::dsp::zeroNonFinite (ch, 2, n);
            if (! isFiniteFast (limiterGain))
                limiterGain = 1.0f;
        }

        if (display)
        {
            const Clock end { 0, origin, offset, beatsPerSample, samplesPerBeat, beats, playStart };
            int inChunk = 0;
            shownStep = ! running ? -1.0f
                      : byHits    ? (float) hitPlace (history.getWritten(), steps, set.swing, set.global.hitSteps, inChunk)
                                  : (float) (end.posAt (n) * div);
        }
    }

    // What the displays show while nothing plays (prepare, reset): publishDisplay may not run again before a page
    // is opened (it runs only while one is read), so they are told at once (F-1893)
    void clearLive() noexcept
    {
        for (int s = 0; s < kNumSlots; ++s)
        {
            sounding[s].store (false, std::memory_order_relaxed);
            liveDrawnPos[s].store (-1.0f, std::memory_order_relaxed);
            liveGateStep[s].store (-1, std::memory_order_relaxed);
        }
    }

    // The displays, once per process () while one is read (relaxed: each value stands alone)
    void publishDisplay() noexcept
    {
        constexpr auto rlx = std::memory_order_relaxed;
        playStep.store (shownStep, rlx);
        for (int s = 0; s < kNumSlots; ++s)
        {
            sounding[s].store (slots[s].isSounding(), rlx);
            liveDrive[s].store (slots[s].getDrive(), rlx);
            for (int t = 0; t < kNumTargets; ++t)
                liveTarget[s][t].store (slots[s].getTarget (t), rlx);
            for (int m = 0; m < kNumMods; ++m)
            {
                liveMod[s][m].store (slots[s].getMod (m), rlx);
                liveModScale[s][m].store (slots[s].getModScale (m), rlx);
            }
            for (int m = 0; m < 2; ++m)
                liveLfoPhase[s][m].store (slots[s].getLfoPhase (m), rlx);
            liveDrawnPos[s].store (slots[s].getDrawnPos(), rlx);
            liveGateStep[s].store (slots[s].isSounding() ? slots[s].getGateStep() : -1, rlx);
        }
        for (int k = 0; k < kNumGlobalMods; ++k)
            liveGlobal[k].store (globalMods[k], rlx);
    }

    // The hits detected so far, one in hitDivider counted (hitTime: the last one's detected sample).
    void countHits (const GlobalSettings& g)
    {
        if (g.hits)
        {
            const auto& det = sideConnected ? hitsSide : hitsIn;
            const bool fromSide = &det == &hitsSide;
            if (fromSide != hitsFromSide)
            {
                hitsFromSide = fromSide; // a side chain came or went: count from its detector's next hit
                seenHits = det.hits();
            }
            seenHits = jmax (seenHits, det.hits() - HitDetector::kLog);
            for (; seenHits < det.hits(); ++seenHits)
                if (hitIndex++ % jmax (1, g.hitDivider) == 0)
                    hitTime = det.hit (seenHits).detected;
        }
        else
        {
            hitTime = -1; // off: nothing counted, and on again from the next hit
            hitIndex = 0;
            seenHits = (sideConnected ? hitsSide : hitsIn).hits();
        }
    }

    // Steps per hit (F-1886): where the pattern is at `counter` (raw steps, straight, 0..steps) in the chunk the last
    // hit started (its perHit steps from step hitChunk x perHit, round the pattern), or -1 while it rests (no hit
    // yet, or the chunk played). The time since the hit counts at the tempo of each stretch (chunkBase up to chunkAt,
    // then chunkRate raw steps a sample). inChunk: the step's place in the chunk.
    double hitPlace (int64_t counter, int steps, double swing, int perHit, int& inChunk) const
    {
        inChunk = 0;
        if (hitChunk < 0 || steps < 1)
            return -1.0;
        const int from = (int) (hitChunk * perHit % steps);
        const double u = swungStepStart (from, swing, steps) + chunkBase + (double) jmax ((int64_t) 0, counter - chunkAt) * chunkRate;
        const double rounds = std::floor (u / steps);
        const double x = jlimit (0.0, (double) steps, u - rounds * steps);
        const int at = jlimit (0, steps - 1, (int) std::floor (swungStepAt (x, swing, steps) + 1.0e-9));
        inChunk = (int) jlimit (0.0, (double) perHit, rounds * steps + at - from);
        return inChunk < perHit ? x : -1.0;
    }

    // The global sources at a control point: the sidechain envelope, the seeded random (a new value
    // on its grid, gliding), the step index.
    void updateGlobals (const EngineSettings& set, const Clock& c, int step, int steps, int div)
    {
        const auto& g = set.global;
        const float elapsed = (float) jmax ((int64_t) 1, c.counter - lastGlobalControl);
        lastGlobalControl = c.counter;

        const float sc = scEnv > 1.0e-5f ? jlimit (0.0f, 1.0f, (gainToDecibels (scEnv) + 48.0f) / 48.0f) : 0.0f;

        const auto index = (int64_t) std::floor (c.posAt (0) / jmax (1.0e-3, g.randomBeats) + 1.0e-9);
        float u, v;
        draw2 (set.seed, 900, index, u, v);
        const float target = 2.0f * u - 1.0f;
        const float glide = (float) (g.randomSmooth * g.randomBeats * c.samplesPerBeat * 0.5);
        randomValue = ! (glide >= 1.0f) ? target : randomValue + (1.0f - std::exp (-elapsed / glide)) * (target - randomValue);

        float stepIndex;
        switch (g.stepMode)
        {
            case 1:  { const int n = jmin (steps, div * 4); stepIndex = n > 1 ? (float) (step % n) / (float) (n - 1) : 0.0f; break; } // the bar
            case 2:  stepIndex = div > 1 ? (float) (step % div) / (float) (div - 1) : 0.0f; break;                                         // the beat
            default: stepIndex = steps > 1 ? (float) step / (float) (steps - 1) : 0.0f; break;                                             // the pattern
        }

        // the hits detected before this control point (the same at every block size), one in hitDivider counted
        float hitPulse = 0.0f;
        countHits (g);
        if (g.hits && hitTime >= 0)
            hitPulse = std::exp (-(float) (c.counter - hitTime) / (float) (jmax (1.0f, g.hitReleaseMs) * 0.001 * sr));

        globalMods[0] = sc; // natural ranges; the depths scale them after each assignment's UNI / BI
        globalMods[1] = randomValue;
        globalMods[2] = stepIndex;
        globalMods[3] = hitPulse;
        globalScales[0] = g.scDepth;
        globalScales[1] = g.randomDepth;
        globalScales[2] = g.stepDepth;
        globalScales[3] = g.hitDepth;
    }

    void sideCoefs (const GlobalSettings& g, float& att, float& rel)
    {
        if (g.scAttackMs != sideAttMs)
        {
            sideAttMs = g.scAttackMs;
            sideAtt = 1.0f - std::exp (-1.0f / (float) (jmax (0.1f, g.scAttackMs) * 0.001 * sr));
        }
        if (g.scReleaseMs != sideRelMs)
        {
            sideRelMs = g.scReleaseMs;
            sideRel = 1.0f - std::exp (-1.0f / (float) (jmax (1.0f, g.scReleaseMs) * 0.001 * sr));
        }
        att = sideAtt;
        rel = sideRel;
    }
    float sideAttMs = std::numeric_limits<float>::quiet_NaN(), sideRelMs = std::numeric_limits<float>::quiet_NaN(), sideAtt = 0.0f, sideRel = 0.0f;

    void followSidechain (const GlobalSettings& g, const float* sl, const float* sr2, int n)
    {
        float att, rel;
        sideCoefs (g, att, rel);
        for (int i = 0; i < n; ++i)
        {
            const float x = jmax (std::abs (sl[i]), std::abs (sr2[i]));
            scEnv += (x > scEnv ? att : rel) * (x - scEnv);
        }
        if (scEnv < 1.0e-9f)
            scEnv = 0.0f;
    }

    // chunkFirst: Steps per hit's chunk starts there (F-1886): a block under it starts again on it, as on step 0,
    // its own settings kept (the rest after the chunk stops it)
    void readBlock (const Pattern& pattern, int lane, int step, int steps, bool running, int64_t loop, int seed, bool firstPass, bool fill,
                    int chunkFirst = 0)
    {
        auto& b = blocks[lane];
        b.on = running && pattern.isOn (lane, step);
        b.start = b.on && (pattern.isStart (lane, step) || step == 0 || step == chunkFirst);
        if (! b.on)
            return;
        int first = step, last = step;
        pattern.blockAt (lane, step, first, last);
        if (step == 0)
            first = 0; // a block never runs on from the end of the pattern
        b.first = jmax (first, chunkFirst);
        b.length = jmax (1, jmin (last, steps - 1) - b.first + 1);
        b.level = pattern.levelAt (lane, first);
        b.shape = pattern.shapeAt (lane, first);
        b.ratchets = pattern.ratchetsAt (lane, first);
        b.offset = b.first == first ? pattern.offsetAt (lane, first) : 0; // cut by a hit: it starts on the hit
        b.locked = pattern.isLocked (lane, first);
        for (int k = 0; k < kLockValues; ++k)
            b.lock[k] = pattern.lockValue (lane, first, k);

        // its condition first: a pass it sits out draws nothing
        if (const int cond = pattern.conditionAt (lane, first); cond != kAlways && ! conditionPlays (cond, loop, firstPass, fill))
        {
            b.on = b.start = false;
            return;
        }

        // its probability: a seeded draw for this block on this loop (the same on every playback)
        if (const float prob = pattern.probabilityAt (lane, first); prob < 1.0f)
        {
            float u, v;
            draw2 (seed, 300 + lane, loop * Pattern::kMaxSteps + first, u, v);
            if (u >= prob)
                b.on = b.start = false;
        }
    }

    // REC: the knob of slot `s` at the start of `step`, written into its lane. Above the engage
    // threshold the steps it holds make one block (its level the highest the knob reached, ramping
    // when the knob clearly rose or fell); below, the step is erased.
    void recordStep (Pattern& into, int s, int step, float knob) { recordInto (into, recording[s], s, step, knob); }

    // REC's rule, for REC and for CAPTURE: `r` is the run the knob of slot `s` is writing.
    static void recordInto (Pattern& into, Recording& r, int s, int step, float knob)
    {
        if (knob <= Slot::kKnobThreshold)
        {
            into.erase (s, step, step);
            r = {};
            return;
        }
        if (r.first < 0 || r.last != step - 1)
            r = { step, step, knob, knob };
        r.last = step;
        r.peak = jmax (r.peak, knob);
        BlockInfo info;
        info.level = (uint8_t) roundToInt (r.peak * 100.0f);
        info.shape = (uint8_t) (knob > r.start + 0.2f && r.start < 0.35f * knob ? Shape::RampUp
                                : r.start > knob + 0.2f && knob < 0.35f * r.start ? Shape::RampDown
                                                                                   : Shape::Hold);
        into.setBlock (s, r.first, step, info);
    }

    // The slot a Chance block starting at `first` plays: by weight, the same on every loop.
    int pickSlot (const EngineSettings& set, int first) const
    {
        float total = 0.0f;
        for (int s = 0; s < kNumSlots; ++s)
            if (set.laneOn[s])
                total += set.weight[s];
        if (total <= 0.0f)
            return -1;
        float u, v;
        draw2 (set.seed, 99, first, u, v);
        float x = u * total;
        for (int s = 0; s < kNumSlots; ++s)
            if (set.laneOn[s] && set.weight[s] > 0.0f)
            {
                if (x < set.weight[s])
                    return s;
                x -= set.weight[s];
            }
        return -1;
    }

    double sr = 44100.0;
    History history;
    Slot slots[kNumSlots];
    double lastBpm = 120.0, nextPpq = 0.0; // the last finite tempo, the host's expected position (F-1096)
    bidoo::dsp::InternalClock intClock; // the internal clock: beats at its last tempo change and samples since
    int lastStep = -1;
    bool laneWasOn[kNumSlots] {};
    BlockState blocks[Pattern::kLanes];
    Recording recording[kNumSlots];
    GestureRing gestures;
    int ratchetSub[kNumSlots] {}, ratchetFirst[kNumSlots] {};
    bool delayed[kNumSlots] {};            // a late block's start, waiting for its moment
    int64_t firstLoop = 0, lastLoop = 0;   // the pass play started on (conditions), the last one seen
    SlotSettings locked[kNumSlots];               // a slot's settings with its block's parameter lock
    const SlotSettings* used[kNumSlots] {};       // what each slot plays this piece
    int chosen = -1; // the slot the Chance block under the play head plays
    int flow[kNumSlots] { 0, 1, 2, 3, 4, 5, 6, 7 }; // dynamic flow: the slots, the last started first
    bool flowWasDynamic = false;
    float globalMods[kNumGlobalMods] {}, globalScales[kNumGlobalMods] {}, scEnv = 0.0f, randomValue = 0.0f;
    bidoo::dsp::HitDetector hitsIn, hitsSide; // the input's attacks, the side chain's (F-1545)
    int64_t hitTime = -1, hitIndex = 0, seenHits = 0; // the last hit counted (detected at), hits seen, counted
    // Steps per hit (F-1886): the chunk the last hit started (-1: none, the pattern rests), that hit's time, the
    // step the pattern rests on
    int64_t hitChunk = -1, chunkHit = -1, chunkAt = -1; // the chunk's count, its hit, where its tempo last changed
    double chunkBase = 0.0, chunkRate = 0.0;            // raw steps walked up to chunkAt, raw steps a sample since
    int heldStep = 0;
    static constexpr int kResting = -2; // lastStep while the pattern waits for a hit
    bool hitsFromSide = false, sideConnected = false;
    int64_t lastGlobalControl = 0;
    float dryL[kChunk] {}, dryR[kChunk] {};
    float sideSafeL[kChunk] {}, sideSafeR[kChunk] {}; // a sidechain block that had NaN or inf in it, cleaned
    float limiterGain = 1.0f, limiterRelease = 0.001f;
    Smooth mDry, mWet, mPanL, mPanR;
    static constexpr int kMasterFade = 64;
    DryDelay masterDry;                                   // the master's dry, as late as the chain (F-1010)
    int masterLatency = 0, masterFrom = 0, masterFadeLeft = 0;

    // scene notes: a switch, a start or a stop waiting for its quantized time; Gate and Latch's state
    int pendingScene = -1;
    bool pendingStart = false, pendingStop = false, pendingDue = false;
    double pendingPpq = 0.0;
    int activeNote = -1;
    bool open = false;
    double patternStart = 0.0, playStart = 0.0; // where a gated pattern started; where this block's starts
    // scene chaining: the waiting switch is the chain's; the count's start (the pass, the switch it follows)
    bool pendingFollow = false, followRunning = false, followEntered = false;
    int64_t followLoop = 0, followAt = 0, followEntryLoop = 0;
    int followCount = 0;
    uint32_t followSerial = 0;
    std::vector<float> monoRight;               // the second side of a mono input
};
} // namespace bidoo::dsp::glitch
