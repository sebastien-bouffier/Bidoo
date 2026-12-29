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
    Pattern* record = nullptr;  // REC: the knobs in control write their moves into this pattern
    int order[kNumSlots] { 0, 1, 2, 3, 4, 5, 6, 7 }; // the slots, in the order the signal goes through them
    bool dynamicFlow = false;   // the slot started last goes first (Turnado's dynamic signal flow)
    GlobalSettings global;
    int law = 0, seed = 1;
    bool internalClock = false;
    double tempo = 120.0;
    int beats = 4, divisions = 4;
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
        pendingStart = pendingStop = pendingDue = false;
        activeNote = -1;
        open = false; // patternStart stays: only a start sets it
        history.prepare (sampleRate, 12.0, 2); // half- and quarter-rate copies for readFast
        for (int s = 0; s < kNumSlots; ++s)
        {
            slots[s].prepare (sampleRate, s);
            slots[s].globals = globalMods;
            slots[s].globalScales = globalScales;
            slots[s].noteTime = &noteTime;
        }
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
        chosen = -1;
        for (auto& w : laneWasOn)
            w = false;
        for (auto& b : blocks)
            b = {};
        for (auto& rec : recording)
            rec = {};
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
    }

    // A host's reset (CLAP reset, a VST3 stop): every slot, the history, the internal clock and the
    // pattern's place back to silence, as after prepare; the scene notes waiting are dropped. Audio
    // thread: allocates nothing; the history forgets at once and zeroes its memory over the next writes
    // (HistoryBuffer::clear: in one go it was 56 MB at 192 kHz, 5.8 ms, 17 blocks of 64 samples; now
    // 0.014 ms), and each slot's recover clears its effects' state.
    void reset()
    {
        pendingScene = -1;
        pendingStart = pendingStop = pendingDue = false;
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
        for (auto& g : globalMods)
            g = 0.0f;
        for (auto& g : globalScales)
            g = 0.0f;
        intClock.reset();
        lastStep = -1;
        chosen = -1;
        for (auto& w : laneWasOn)
            w = false;
        for (auto& b : blocks)
            b = {};
        for (auto& rec : recording)
            rec = {};
        limiterGain = 1.0f;
        masterDry.clear();
        masterLatency = masterFrom = masterFadeLeft = 0;
        for (auto* g : { &mDry, &mWet, &mPanL, &mPanR })
            g->prepare (sr);
        playStep.store (-1.0f);
        shownStep = -1.0f;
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
                        pendingScene = -1;
                        if (pendingStart)
                        {
                            open = true;
                            patternStart = pendingPpq;
                            restart();
                        }
                        if (pendingStop)
                            open = false;
                        pendingStart = pendingStop = pendingDue = false;
                        scenes.reread (n - done);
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
    std::atomic<float> liveDrawnPos[kNumSlots] {};        // the drawn envelope's position, 0..1, -1 while not running
    std::atomic<float> liveGlobal[3] {}; // the sidechain envelope, the random value, the step index (0..1, -1..1, 0..1)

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
        bool locked = false;
        float lock[kLockValues] {};
    };

    // A knob's moves being written into its lane (REC): the run of steps it has held up so far.
    struct Recording
    {
        int first = -1, last = -1;
        float start = 0.0f, peak = 0.0f;
    };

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

        for (int i = 0; i < n;)
        {
            const Clock c { history.getWritten(), origin, offset + i, beatsPerSample, samplesPerBeat, beats, playStart };
            const double stepF = c.posAt (0) * div;
            const int step = jlimit (0, steps - 1, (int) std::floor (stepF + 1.0e-9));
            const double toNext = ((double) (step + 1) - stepF) / div * samplesPerBeat;
            const int toControl = kControl - (int) (c.counter % kControl);
            const int len = (int) std::min (std::max (1.0, std::ceil (toNext - 1.0e-6)), (double) jmin (toControl, n - i)); // clamped before the cast (F-1096)

            const bool stepChanged = ! running || step != lastStep;
            const bool control = c.counter % kControl == 0 || stepChanged;
            if (control)
                updateGlobals (set, c, step, steps, div);
            takeNotes (c.counter);
            if (stepChanged)
            {
                // REC: the knobs in control write the step they start
                if (set.record != nullptr && running)
                    for (int s = 0; s < kNumSlots; ++s)
                    {
                        if (set.slots[s].knobInControl && set.laneOn[s])
                            recordStep (*set.record, s, step, set.slots[s].knob);
                        else
                            recording[s] = {};
                    }
                // the blocks under the play head, read again when the step changes
                const auto loop = (int64_t) std::floor ((c.ppqAt (0) - c.patternStart) / beats + 1.0e-9);
                for (int lane = 0; lane < Pattern::kLanes; ++lane)
                    readBlock (pattern, lane, step, steps, running, loop, set.seed);
                // a Chance block plays one slot, picked by weight when it starts
                auto& ch = blocks[Pattern::kChanceLane];
                if (ch.on && (ch.start || chosen < 0))
                    chosen = pickSlot (set, ch.first);
                if (! ch.on)
                    chosen = -1;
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
                    on = set.laneOn[s] && b.on;
                    start = on && stepChanged && b.start;
                    const float t = (float) ((stepF - b.first) / b.length);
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
            lastStep = running ? step : -1;

            history.write (l + i, r + i, len);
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
            shownStep = running ? (float) (end.posAt (n) * div) : -1.0f;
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
        }
        for (int k = 0; k < 3; ++k)
            liveGlobal[k].store (globalMods[k], rlx);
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

        globalMods[0] = sc; // natural ranges; the depths scale them after each assignment's UNI / BI
        globalMods[1] = randomValue;
        globalMods[2] = stepIndex;
        globalScales[0] = g.scDepth;
        globalScales[1] = g.randomDepth;
        globalScales[2] = g.stepDepth;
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

    void readBlock (const Pattern& pattern, int lane, int step, int steps, bool running, int64_t loop, int seed)
    {
        auto& b = blocks[lane];
        b.on = running && pattern.isOn (lane, step);
        b.start = b.on && (pattern.isStart (lane, step) || step == 0);
        if (! b.on)
            return;
        int first = step, last = step;
        pattern.blockAt (lane, step, first, last);
        if (step == 0)
            first = 0; // a block never runs on from the end of the pattern
        b.first = first;
        b.length = jmax (1, jmin (last, steps - 1) - first + 1);
        b.level = pattern.levelAt (lane, first);
        b.shape = pattern.shapeAt (lane, first);
        b.ratchets = pattern.ratchetsAt (lane, first);
        b.locked = pattern.isLocked (lane, first);
        for (int k = 0; k < kLockValues; ++k)
            b.lock[k] = pattern.lockValue (lane, first, k);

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
    void recordStep (Pattern& into, int s, int step, float knob)
    {
        auto& r = recording[s];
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
    int ratchetSub[kNumSlots] {}, ratchetFirst[kNumSlots] {};
    SlotSettings locked[kNumSlots];               // a slot's settings with its block's parameter lock
    const SlotSettings* used[kNumSlots] {};       // what each slot plays this piece
    int chosen = -1; // the slot the Chance block under the play head plays
    int flow[kNumSlots] { 0, 1, 2, 3, 4, 5, 6, 7 }; // dynamic flow: the slots, the last started first
    bool flowWasDynamic = false;
    float globalMods[3] {}, globalScales[3] {}, scEnv = 0.0f, randomValue = 0.0f;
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
    std::vector<float> monoRight;               // the second side of a mono input
};
} // namespace bidoo::dsp::glitch
