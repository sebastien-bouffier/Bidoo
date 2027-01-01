#pragma once

// The history buffer and the Phase 1 effects.
//
// Mangle's glitch engine (effects/glitch, moved from Mangle unchanged), shared with cOPIA (Bidoo VCV).
// BIDOO_DSP_GLITCH_LITE leaves out Spectral, Texture, Cross Mod, Resonator and Modal (the last four need
// Bidoo::mutable): they pass their input through. Freeze to Corrupt stay: their FFT is src/Fft.cpp (pffft).
//
// Every capture effect (Repeat, Reverser, Slicer) reads the one history buffer: the plugin's input,
// always recording, addressed by a sample counter. Engaging one before audio arrives is never
// silent, and a slice "one beat ago" is just an address. Reads go through a Tap, which crossfades
// a few milliseconds whenever it jumps, so slice edges never click.
//
// Here: the helpers, class Effect (its interface, the dispatch and every state) and the code they share; each
// family's code is in its own header, included at the end: EffectsTape.h, EffectsPitch.h, EffectsDrive.h,
// EffectsFilters.h, EffectsCapture.h, EffectsSpectral.h, EffectsReverb.h, EffectsMutable.h.

#include "EffectDefs.h"
#include "../../core/Math.h"
#include "../../core/Random.h"
#include "../../delay/BandLimitedWrite.h"
#include "../../delay/FractionalReads.h"
#include "../../delay/GranularPitchShifter.h"
#include "../../delay/HistoryTap.h"
#include "../../delay/ModDelayLine.h"
#include "../../dynamics/HitDetector.h"
#include "SpectralFx.h"
#ifndef BIDOO_DSP_GLITCH_LITE
#include "SpectralDelay.h"
#include "../../effects/mutable/CrossModulator.h"
#include "../../effects/mutable/ModalFx.h"
#include "../../effects/mutable/Resonator.h"
#include "../../effects/mutable/Texture.h"
#endif
#include "../../filters/TptSvf.h"
#include "../../filters/VocoderBank.h"
#include "../../oversampling/IirHalfBand.h"
#include "../../reverb/FdnEcoReverb.h"
#include "../../shaping/AdaaTanhTable.h"
#include "../../synth/KaiserBlep.h"
#include "../../time/Clock.h"
#include <algorithm>
#include <climits>
#include <cstdint>
#include <vector>

namespace bidoo::dsp::glitch
{
// ---------------------------------------------------------------------------------------------
// The history buffer and the crossfading read head: bidoo-dsp's HistoryBuffer (with two decimated
// copies, half and quarter rate, that band-limit a read faster than real time: readFast) and
// CrossfadeTap (delay/HistoryTap.h).
using History = bidoo::dsp::HistoryBuffer;
using Tap = bidoo::dsp::CrossfadeTap;

// ---------------------------------------------------------------------------------------------
// Where the slot is, sample by sample: bidoo-dsp's Clock (time/Clock.h), moved from here unchanged
// (bit-identical).
using Clock = bidoo::dsp::Clock;

// Counter-based randomness: the same (seed, slot, index) gives the same draw on every loop,
// after a jump of the playhead and in an offline render (bidoo-dsp's splitmix64).

inline void draw2 (int seed, int slot, int64_t index, float& a, float& b)
{
    const uint64_t h = bidoo::dsp::splitmix64 ((uint64_t) (uint32_t) seed * 0x100000001b3ull ^ (uint64_t) slot << 56 ^ (uint64_t) index);
    a = (float) (h >> 40) / (float) (1 << 24);
    b = (float) ((h >> 16) & 0xffffff) / (float) (1 << 24);
}

inline double semitonesToRatio (int st) { return std::pow (2.0, st / 12.0); }

// Topology-preserving state variable filter (Cytomic), stereo: bidoo-dsp's TptSvf per channel,
// with Mangle's own mapping (10 Hz .. 0.49 fs, g = tan in float, Q floored at 0.1).
class Svf
{
public:
    void reset()
    {
        for (auto& s : svf)
            s.reset();
    }

    void set (float freq, float q, double sr)
    {
        const float f = jlimit (10.0f, (float) (sr * 0.49), freq);
        const float g = std::tan (Pi<float>::pi * f / (float) sr);
        k = 1.0f / jmax (0.1f, q);
        for (auto& s : svf)
            s.setCoefficients (g, k);
        gNow = g;
        rampLeft = 0;
    }

    // To (freq, q) over `len` samples, the coefficients gliding sample by sample (step() before each
    // sample's ticks), so a frequency or Q set at the control rate does not step (zipper). Unchanged
    // coefficients: nothing to glide, the filter costs what it did.
    void glide (float freq, float q, double sr, int len)
    {
        const float f = jlimit (10.0f, (float) (sr * 0.49), freq);
        const float g = std::tan (Pi<float>::pi * f / (float) sr), kk = 1.0f / jmax (0.1f, q);
        if (g == gNow && kk == k && rampLeft == 0)
            return;
        gStep = (g - gNow) / (float) len;
        kStep = (kk - k) / (float) len;
        gEnd = g;
        kEnd = kk;
        rampLeft = len;
    }

    void step()
    {
        if (rampLeft <= 0)
            return;
        if (--rampLeft == 0)
        {
            gNow = gEnd;
            k = kEnd;
        }
        else
        {
            gNow += gStep;
            k += kStep;
        }
        for (auto& s : svf)
            s.setCoefficients (gNow, k);
    }

    float tick (int ch, float v0, int mode)
    {
        const auto o = svf[ch].process (v0);
        switch (mode)
        {
            case 1:  return o.lp;                 // low pass
            case 2:  return o.hp;                 // high pass
            case 3:  return o.bp * k;             // band pass (unity at the centre)
            case 4:  return v0 - k * o.bp;        // notch
            default: return v0;
        }
    }

private:
    float k = 1.0f, gNow = 0.0f;
    float gStep = 0.0f, kStep = 0.0f, gEnd = 0.0f, kEnd = 1.0f;
    int rampLeft = 0;
    bidoo::dsp::TptSvf<float> svf[2];
};

// ModDelayLine::readHermite's 4-point Hermite read, at an age given as a whole part and a fraction
// (`whole` samples behind the newest one, then `frac` further): Delay's line holds seconds, and a
// float age that long keeps too few bits of fraction for a gliding read.
//
// `fresh`: how many samples were pushed since the line was last forgotten (F-1009: a slot starting
// from silence forgets its Delay line instead of zeroing megabytes in one block); older ones read 0.
// Once `fresh` covers the whole line every sample is new and the plain reads are taken.
// Each read has a plain form and a form with `fresh`, not a default fresh = INT_MAX: inlined with that
// constant, GCC analysed the fresh branch for ages near INT_MAX and warned of an overflow there
// (-Waggressive-loop-optimizations, F-2022); the plain form has no such branch.
inline float freshAt (const bidoo::dsp::ModDelayLine& b, int age, int fresh) { return age < fresh ? b.at (age) : 0.0f; }

inline float hermiteAt (const bidoo::dsp::ModDelayLine& b, int whole, float frac)
{
    if (whole == 0) // under one sample: no newer sample to interpolate with
        return b.at (0) + frac * (b.at (1) - b.at (0));
    const float xm1 = b.at (whole - 1), x0 = b.at (whole), x1 = b.at (whole + 1), x2 = b.at (whole + 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * frac + c2) * frac + c1) * frac + x0;
}

inline float hermiteAt (const bidoo::dsp::ModDelayLine& b, int whole, float frac, int fresh)
{
    if (whole + 2 < fresh)
        return hermiteAt (b, whole, frac);
    if (whole == 0)
        return freshAt (b, 0, fresh) + frac * (freshAt (b, 1, fresh) - freshAt (b, 0, fresh));
    const float xm1 = freshAt (b, whole - 1, fresh), x0 = freshAt (b, whole, fresh),
                x1 = freshAt (b, whole + 1, fresh), x2 = freshAt (b, whole + 2, fresh);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * frac + c2) * frac + c1) * frac + x0;
}

// A read at an age that holds for the block (a comb tuned to a note): 6-point Lagrange
// (bidoo-dsp's FractionalReads.h), its weights once per block; Hermite under two samples, where
// Lagrange has too few newer samples.
struct FixedRead
{
    FixedRead() = default;
    explicit FixedRead (double age) : whole ((int) age), frac ((float) (age - (double) (int) age))
    {
        if (whole >= 2)
            bidoo::dsp::lagrange6Weights (frac, h);
    }

    float read (const bidoo::dsp::ModDelayLine& b) const
    {
        if (whole < 2)
            return hermiteAt (b, whole, frac);
        float acc = 0.0f;
        for (int k = 0; k < 6; ++k)
            acc += h[k] * b.at (whole + k - 2);
        return acc;
    }

    float read (const bidoo::dsp::ModDelayLine& b, int fresh) const
    {
        if (whole < 2)
            return hermiteAt (b, whole, frac, fresh);
        if (whole + 3 < fresh) // the six reads, the newest at whole + 3, are all fresh
            return read (b);
        float acc = 0.0f;
        for (int k = 0; k < 6; ++k)
            acc += h[k] * freshAt (b, whole + k - 2, fresh);
        return acc;
    }

    int whole = 0;
    float frac = 0.0f;
    float h[6] {};
};

// ---------------------------------------------------------------------------------------------
// Every effect, one class with one state per kind (a slot can change effect). The capture effects
// (Repeat, Reverser, Slicer, Tape, Grain) read the history; the others process the chain's signal.
// Delay, Crystal and Reverb keep the dry signal in their output, so a slot's mix is their send.
// Texture, Cross Mod, Resonator and Modal (bidoo-dsp's effects/mutable) give the wet signal only, a little late
// (latency()): the slot delays its own dry signal by the same amount, so the two stay in phase.
class Effect
{
public:
    void prepare (double sampleRate)
    {
        sampleRate = safeSampleRate (sampleRate); // (F-1096)
        sr = sampleRate;
        xfSamples = jmax (8, (int) (sampleRate * 0.003));
        delayFadeLen = jmax (1, (int) (sampleRate * 0.02)); // the Delay's change of mode (F-1916, F-1918)
        // the longest delay: the Delay's Free time at its top (2 s) on the offset's late side (1.5 times: 3 s) and the
        // tape's wow over it (F-1890: the line held 2.5 s and cut that time short); the comb filter, the flanger, Crystal
        delayMax = (int) (sampleRate * 3.05);
        combGlide = 1.0 - std::exp (-1.0 / (0.005 * sampleRate));
        for (auto& b : delayLine)
            b.prepare (delayMax + 4);
        // Diffuse's allpasses in the loop, a little longer on the right
        static constexpr double kDiffuseMs[2][kDiffuseStages] = { { 4.1, 6.9, 10.7, 16.3 }, { 4.6, 7.4, 11.9, 15.1 } };
        for (int ch = 0; ch < 2; ++ch)
            for (int k = 0; k < kDiffuseStages; ++k)
            {
                diffuseLen[ch][k] = jmax (1, (int) (kDiffuseMs[ch][k] * 0.001 * sampleRate));
                diffuseBuf[ch][k].assign ((size_t) diffuseLen[ch][k], 0.0f);
                diffusePos[ch][k] = 0;
            }
        tonalMax = (int) (sampleRate / 25.0); // Tonalizer: down to 25 Hz
        for (auto& v : tonalLine)
            for (auto& b : v)
                b.prepare (tonalMax + 4);
        bidoo::dsp::KaiserBlepTables::get(); // built here, never on the audio thread (Ring)
        (void) paramDef (Fx::Repeat, 0);     // the parameter table and the filter's range each block reads, built
        (void) freqMap();                    // here and not by the first process, on the audio thread (F-1809)
        reverb.prepare (sampleRate);
        pitchGuide.prepare (sampleRate);
        pitchL.prepare (sampleRate);
        pitchR.prepare (sampleRate);
        spectralKit.prepare (sampleRate);
#ifndef BIDOO_DSP_GLITCH_LITE
        spectral.prepare (sampleRate);
        texture.prepare (sampleRate, 512);
        crossMod.prepare (sampleRate, 512);
        resonator.prepare (sampleRate, 512);
        modal.prepare (sampleRate, 512);
        noise = noiseSeed;
#endif
        activeFx = Fx::Off;
        // the Vocoder: sixteen bands of 100 Hz .. 8 kHz, the bank's voiced path alone (no noise, no direct highs),
        // the carrier as it comes (F-2011)
        if (vocBank.empty())
            vocBank.resize (1);
        {
            bidoo::dsp::VocoderBank& voc = vocBank.front();
            voc.prepare (sampleRate);
            bidoo::dsp::VocoderLayout layout;
            layout.bands = kVocBands;
            layout.lowHz = 100.0;
            layout.highHz = 8000.0;
            voc.setLayout (layout);
            bidoo::dsp::VocoderUnvoiced unvoiced;
            unvoiced.noiseDb = unvoiced.directDb = -96.0;
            voc.setUnvoiced (unvoiced);
            voc.setLevel (kVocLevelDb);
        }
        vocRelease = vocFormant = -1.0e9;
        (void) bidoo::dsp::ResampleKernel::shared (bidoo::dsp::ResampleQuality::Fast); // readHistory's slow kernel, made here and not on the audio thread
        (void) bidoo::dsp::StepKernels::shared(); // and the history's pitchDown (History::prepare makes it too, with its copies)
        reset();
        clearTails();
        tailsDirty = tailsDue = 0; // the buffers were just made, empty
    }

    void reset()
    {
        combDelay = -1.0; // the comb's next length is taken as it is
        phaserLive = false; // the phaser's coefficients again from its LFO, not from where they were
        tap.reset();
        gateEnv = 1.0f;
        gateStep = -1;
        gateHpX = gateHpY = gateDet = 0.0f;
        gateHold = 0;
        lastSlice = -1;
        repeatIndex = 0;
        repeatGain = 1.0f;
        tapLive = false;
        headFresh = true; // Stretch, Varispeed: their heads again from the next sample
    }

    // After the slot's output went non-finite (Slot::process): every state back to silence, as a
    // start from silence does, and every big buffer too (cleared before its next use: the one that
    // plays now on the next piece). Never called while the output is finite, so it changes nothing
    // there; allocates nothing.
    void recover()
    {
        reset();
        clearTails();
        tailsDue |= kDelayTail | kTonalTail | kReverbTail | kPitchTail;
        modPhase = 0.0; // Flanger, Phaser: their LFO from the start, as after prepare
        spectralKit.clear();
#ifndef BIDOO_DSP_GLITCH_LITE
        spectral.clear();
        texture.reset();
        crossMod.reset();
        resonator.reset();
        modal.reset();
        noise = noiseSeed;
#endif
    }

    // A block starts at the sub-block's first sample. `continuing`: the slot was sounding, so the
    // read head crossfades from where it was.
    void trigger (Fx fx, const float* p, const Clock& c, bool continuing)
    {
#ifndef BIDOO_DSP_GLITCH_LITE
        const NoiseScope noiseScope (noise);
#endif
        const Tap before = tap;
        reset();
        if (continuing)
            tap = before;
        else
            clearTails();
        trigCounter = c.counter;
        tapePos = (double) c.counter;
        grainLeft[0] = grainLeft[1] = grainWait[0] = 0;
        grainWait[1] = -1; // half a grain, once the size is known
        grainIndex = 0;
        switch (fx)
        {
            case Fx::Repeat:
            {
                // the first slice is what plays now; the repeats come from it
                sliceLen = jmax (32.0, lengthBeats (paramDef (fx, 0), p[0]) * c.samplesPerBeat);
                segStart = c.counter;
                segLen = sliceLen;
                repeatFrom = (double) c.counter;
                tap.jump ((double) c.counter, 1.0, crossfadeFor (sliceLen));
                break;
            }
            case Fx::Pitch:
                if (! continuing || activeFx != fx)
                {
                    useTail (kPitchTail);
                    if (continuing) // another effect played: nothing was recorded meanwhile
                    {
                        pitchGuide.reset();
                        pitchL.reset();
                        pitchR.reset();
                    }
                    pitchGuide.setSemitones (pitchSemitones (p));
                    pitchGuide.engage();
                }
                break;
            case Fx::Reverser:
                segStart = c.counter;
                segLen = 0.0; // starts a segment on the first sample
                chunk = -1;
                break;
            case Fx::Reactor:
                tap.jump ((double) c.counter, 1.0, xfSamples); // live until a transient
                reactorLooping = false;
                break;
            case Fx::FilterPattern:
                svf.set (std::exp (std::log (60.0f)), 0.7f, sr);
                break;
#ifndef BIDOO_DSP_GLITCH_LITE
            case Fx::Spectral:
                if (! continuing)
                    spectral.clear(); // only this effect's frames (a second of them): not for every slot start
                break;
#endif
            case Fx::Freeze: case Fx::Smear: case Fx::Scatter: case Fx::Spread:
            case Fx::Twist: case Fx::Cascade: case Fx::Corrupt:
                if (! continuing || activeFx != fx)
                    spectralKit.restart(); // on the input it has recorded
                break;
            case Fx::Delay:
                if (activeFx != fx)
                {
                    delayMode = -1; // after another effect: the style's loop starts afresh (F-1889), no crossfade
                    delayFadeLeft = 0;
                }
                break;
            case Fx::Crystal:
                crystalPhase = 1.0; // the first grain now, the second half a grain later
                crystalHalf = false;
                crystalOn[0] = crystalOn[1] = false;
                if (activeFx != fx) // after another effect: its loop's filters from silence (clearTails did it otherwise)
                {
                    crystalLp[0].reset();
                    crystalLp[1].reset();
                    crystalHp[0] = crystalHp[1] = 0.0f;
                }
                break;
#ifndef BIDOO_DSP_GLITCH_LITE
            case Fx::Texture:
                texture.trigger(); // a grain now, or the read point starts over. Its recording is not cleared: it listens while the slot rests
                break;
            case Fx::CrossMod:
                if (! continuing || activeFx != fx)
                    crossMod.reset(); // starts from silence, whatever the buffer size (the slot stops being fed a few samples after its fade)
                break;
            case Fx::Resonator:
                if (! continuing || activeFx != fx)
                    resonator.reset(); // what rang the last time it played has gone
                break;
            case Fx::Modal:
                if (! continuing || activeFx != fx)
                    modal.reset();
                break;
#endif
            default:
                break;
        }
        activeFx = fx;
    }

    // The vendored code draws from stmlib's random sequence, one per thread: this effect lends it its own state (F-067).
    // seedNoise: that state's start (Slot::prepare gives each slot its own), taken again at prepare and recover.
    // seedRandom seeds the thread's shared state, which no effect reads any more (kept for older tests).
#ifndef BIDOO_DSP_GLITCH_LITE
    static void seedRandom (uint32_t seed) { stmlib::Random::Seed (seed); }
    void seedNoise (uint32_t seed) { noise = noiseSeed = seed; }
#endif

    // The delay, in samples, between the slot's input and this effect's wet output (0 for the others).
    int latency (Fx fx, const float* p) const
    {
        switch (fx)
        {
#ifndef BIDOO_DSP_GLITCH_LITE
            case Fx::Texture:   return texture.latencySamples();
            case Fx::CrossMod:  return crossMod.latencySamples() + (crossModType (p) == 6 ? crossMod.vocoderExtraLatencySamples() : 0);
            case Fx::Resonator: return resonator.latencySamples();
            case Fx::Modal:     return modal.latencySamples();
#endif
            case Fx::Freeze: case Fx::Smear: case Fx::Scatter: case Fx::Spread:
            case Fx::Twist: case Fx::Cascade: case Fx::Corrupt:
                return spectralKit.latencySamples(); // a frame and a hop
            // no delay while the shift is 0: the shifter passes its input through
            case Fx::Pitch:     return std::abs (pitchSemitones (p)) > 0.01f ? (int) pitchGuide.latency() : 0;
            case Fx::Drive:
            {
                const int curve = stepValue (paramDef (fx, 0), p[0]);
                return isFoldCurve (curve) ? kDriveFoldLatency : curve == kDriveDegrade ? kDriveDegradeLatency : 0;
            }
            default:            return 0;
        }
    }

    // The most latency() can give at this rate, after prepare: what the slot's dry delay must hold (F-1796).
    int longestLatency() const
    {
        int most = std::max ({ spectralKit.latencySamples(), (int) pitchGuide.latency(), (int) kDriveFoldLatency,
                               (int) kDriveDegradeLatency });
#ifndef BIDOO_DSP_GLITCH_LITE
        most = std::max ({ most, texture.latencySamples(), crossMod.latencySamples() + crossMod.vocoderExtraLatencySamples(),
                           resonator.latencySamples(), modal.latencySamples() });
#endif
        return most;
    }

    // A slot at rest: Texture keeps recording what comes in, so that the next block has something
    // to play; record only (Texture::listen: nothing is synthesised while nobody hears it). `base`
    // is the slot's P1..P5 knobs. Pitch records too, so that its block is heard one hop after its start.
    void listen (Fx fx, const float* base, const float* inL, const float* inR, int n)
    {
        if (fx == Fx::Pitch)
        {
            useTail (kPitchTail); // a clear still due (after a reset) comes before the recording
            for (int i = 0; i < n; ++i)
            {
                pitchGuide.feed (0.5f * (inL[i] + inR[i]));
                pitchL.feed (inL[i]);
                pitchR.feed (inR[i]);
            }
            return;
        }
        if (isSpectralKit (fx))
            return spectralKit.feed (inL, inR, n); // so that its block is heard one hop after its start
        spectralKit.forget();
#ifdef BIDOO_DSP_GLITCH_LITE
        (void) base;
#else
        if (fx != Fx::Texture)
            return;
        const NoiseScope noiseScope (noise);
        const int mode = stepValue (paramDef (fx, 0), base[0]);
        if (mode != texture.mode())
            texture.setMode (mode);
        texture.listen (inL, inR, n);
#endif
    }

    // Wet signal for n samples: `inL/inR` the chain's signal (the gate), the history for the rest.
    void process (Fx fx, const float* p, int seed, int slot, const History& h, const Clock& c,
                  const float* inL, const float* inR, float* outL, float* outR, int n,
                  const float* scL = nullptr, const float* scR = nullptr)
    {
#ifndef BIDOO_DSP_GLITCH_LITE
        const NoiseScope noiseScope (noise);
#endif
        if (! isSpectralKit (fx))
            spectralKit.forget(); // what it recorded is not what comes before its next block
        switch (fx)
        {
            case Fx::Repeat:   repeat (p, h, c, outL, outR, n); break;
            case Fx::Reverser: reverser (p, h, c, outL, outR, n); break;
            case Fx::Slicer:   slicer (p, seed, slot, h, c, outL, outR, n); break;
            case Fx::Gate:     gate (p, c, inL, inR, scL, scR, outL, outR, n); break;
            case Fx::Tape:     tape (p, h, c, outL, outR, n); break;
            case Fx::Stretch:  stretch (p, h, c, outL, outR, n); break;
            case Fx::Varispeed: varispeed (p, h, c, outL, outR, n); break;
            case Fx::Pitch:    pitch (p, inL, inR, outL, outR, n); break;
            case Fx::Grain:    grain (p, seed, slot, h, c, outL, outR, n); break;
            case Fx::Crystal:  crystal (p, seed, slot, c, inL, inR, outL, outR, n); break;
            case Fx::Crush:    crush (p, inL, inR, outL, outR, n); break;
            case Fx::Drive:    drive (p, inL, inR, outL, outR, n); break;
            case Fx::Ring:     ring (p, inL, inR, outL, outR, n); break;
            case Fx::Delay:    delay (p, c, inL, inR, outL, outR, n); break;
            case Fx::Filter:   filterFx (p, inL, inR, outL, outR, n); break;
            case Fx::Reverb:   reverbFx (p, inL, inR, outL, outR, n); break;
            case Fx::Flanger:  flanger (p, inL, inR, outL, outR, n); break;
            case Fx::Phaser:   phaser (p, c, inL, inR, outL, outR, n); break;
            case Fx::Vowel:    vowel (p, inL, inR, outL, outR, n); break;
            case Fx::Reactor:  reactor (p, h, c, inL, inR, outL, outR, n); break;
            case Fx::Tonalizer: tonalizer (p, inL, inR, outL, outR, n); break;
            case Fx::Vocoder:  vocoder (p, inL, inR, outL, outR, n); break;
#ifndef BIDOO_DSP_GLITCH_LITE
            case Fx::Spectral: spectralFx (p, seed, slot, c, inL, inR, outL, outR, n); break;
#endif
            case Fx::FilterPattern: filterPattern (p, c, inL, inR, outL, outR, n); break;
#ifndef BIDOO_DSP_GLITCH_LITE
            case Fx::Texture:   textureFx (p, inL, inR, outL, outR, n); break;
            case Fx::CrossMod:  crossModFx (p, inL, inR, scL != nullptr ? scL : inL, scR != nullptr ? scR : inR, outL, outR, n); break;
            case Fx::Resonator: resonatorFx (p, inL, inR, outL, outR, n); break;
            case Fx::Modal:     modalFx (p, inL, inR, outL, outR, n); break;
#endif
            case Fx::Freeze: case Fx::Smear: case Fx::Scatter: case Fx::Spread:
            case Fx::Twist: case Fx::Cascade: case Fx::Corrupt:
                spectralKitFx (fx, p, seed, slot, c, inL, inR, outL, outR, n);
                break;
            default:
                std::copy (inL, inL + n, outL);
                std::copy (inR, inR + n, outR);
                break;
        }
    }

    int drawnGateStep() const { return gateStep; } // the Gate's drawn step at the block's end, -1 outside Drawn

private:
    int crossfadeFor (double segment) const { return jlimit (4, xfSamples, (int) (segment * 0.25)); }

    // A slice that would start at `at` (a history position) starts instead xf samples before an attack
    // the input's detector heard starting up to 50 ms (half the slice at most) before it, so the slice
    // keeps its transient (F-1545); an attack within 2 ms of `at` (on the grid) or none: `at` unchanged.
    double anchorBack (double at, double len, int64_t now, int xf) const noexcept
    {
        if (hitLog == nullptr)
            return at;
        const double window = jmin (0.5 * len, 0.050 * sr), tolerance = 0.002 * sr;
        int64_t onset = 0;
        if (window > tolerance
            && hitLog->latestOnset ((int64_t) std::ceil (at - window), (int64_t) std::floor (at - tolerance), now, onset))
            return (double) (onset - xf);
        return at;
    }

    // What rings on after the input stops (echoes, the reverb): cleared when a slot starts from silence.
    // The big buffers (the delay line, the Tonalizer's combs, the reverb: about a megabyte) are only
    // marked: the effect that uses one clears it before it next plays (useTail), and only if something
    // was written since it was last cleared. Clearing them all here made every slot start a load spike,
    // whatever its effect; the output is the same.
    void clearTails()
    {
        tailsDue |= tailsDirty & ~kPitchTail; // Pitch's buffers hold what came in while the slot rested (listen)
        delayTime = delayReadAge = delayTimeR = delayReadAgeR = -1.0;
        toneL = toneR = 0.0f;
        for (auto& a : delayAdaa)
            a.reset();
        delayHp[0] = delayHp[1] = delayLp2[0] = delayLp2[1] = 0.0f;
        delayFadeLeft = 0;
        delayQuiet = true;
        crystalLp[0].reset();
        crystalLp[1].reset();
        crystalHp[0] = crystalHp[1] = 0.0f;
        delayWow[0] = delayFlutter[0] = 1.0;
        delayWow[1] = delayFlutter[1] = 0.0;
        svf.reset();
        patternFreq = -1.0f;
        for (auto& t : tonalLp)
            t[0] = t[1] = 0.0f;
        for (auto& a : allpass)
            a[0] = a[1] = 0.0f;
        phaserLast[0] = phaserLast[1] = 0.0f;
        for (auto& f : formant)
            f.reset();
        vocDue = true; // the bank cleared before it next plays (its reset designs its bands: not on every start)
        for (auto& ph : sawPhase)
            ph = 0.0;
        reactorFast = reactorSlow = 0.0f;
        reactorHoldoff = 0;
        reactorLooping = false;
        crushPhase = 1.0f;
        holdL = holdR = 0.0f;
        dcIn[0] = dcIn[1] = dcOut[0] = dcOut[1] = 0.0f;
        for (auto& a : driveAdaa)
            a.reset();
        for (auto& o : driveOs)
            o.reset();
        clearDegrade();
        for (auto& f : dualSvf)
            f.reset();
        ringPhase[0] = ringPhase[1] = 0.0;
    }

    enum Tail { kDelayTail = 1, kTonalTail = 2, kReverbTail = 4, kPitchTail = 8 };

    // An effect about to use one of the big buffers: cleared first if a start from silence asked for it.
    void useTail (Tail t)
    {
        if ((tailsDue & t) != 0)
        {
            switch (t)
            {
                case kDelayTail:
                    delayFresh = 0; // forgotten, not zeroed: the reads see silence past what came in since
                    for (auto& ch : diffuseBuf) // a few kilobytes
                        for (auto& b : ch)
                            std::fill (b.begin(), b.end(), 0.0f);
                    break;
                case kTonalTail:
                    for (auto& v : tonalLine)
                        for (auto& b : v)
                            b.clear();
                    break;
                case kReverbTail:
                    reverb.reset();
                    reverbLoLp[0] = reverbLoLp[1] = reverbLoHold[0] = reverbLoHold[1] = 0.0f;
                    reverbLoPhase = 1.0f;
                    break;
                case kPitchTail:
                    pitchGuide.reset();
                    pitchL.reset();
                    pitchR.reset();
                    break;
            }
            tailsDue &= ~t;
        }
        tailsDirty |= t;
    }

    // A read head on the history moving `rate` samples per sample: Hermite up to one sample per
    // sample; faster (Tape's scratch, Grain's pitch up), band-limited for the speed it really moves
    // at, `step` (History::readFast: a sinc kernel on the decimated copy that fits), so neither the
    // interpolation's images nor what lies above sr / (2 step) fold back as inharmonic aliases.
    // Slower than real time too (F-1011): Hermite's images of a slowed-down sound come back as
    // audible inharmonic tones (a 5 kHz sine at half speed), so every read between samples goes
    // through a kernel. From 1x down to StepKernels::kDownBelow (0.9x) the 16-tap Fast kernel (66 dB,
    // its phases blended once for both channels; a read on a sample exactly stays the sample): its
    // transition, centred on 0.5, lets the top of the band's images through ~8 dB down, but there they
    // land above 0.45 of the output rate. Slower, the history's pitchDown kernel (readFast at k = 0:
    // 64 taps, 90 dB, its stop band from 0.5 of the source rate; F-2007), as the >1x reads cost; the
    // two cross over the 2 % of speed under 0.9x, so a moving speed (Tape's stops, Varispeed's ramp)
    // does not jump (as VCV's BidooStepRead, F-2012). Within a kernel's half width of the newest sample
    // its newer taps would all read that one sample, so there Hermite takes over, crossfaded over one
    // more half width.
    static void readHistory (const History& h, double pos, double rate, double step, int64_t now, float& a, float& b)
    {
        const double speed = std::abs (rate);
        if (speed > 1.0)
        {
            h.readFast (pos, step, now, a, b);
            return;
        }
        constexpr double kCross = 0.02;
        const double plain = (speed - (bidoo::dsp::StepKernels::kDownBelow - kCross)) / kCross; // the Fast kernel's share
        if (plain >= 1.0)
        {
            readSlow (h, pos, now, false, a, b);
            return;
        }
        readSlow (h, pos, now, true, a, b);
        if (plain <= 0.0)
            return;
        float pa, pb;
        readSlow (h, pos, now, false, pa, pb);
        const float w = (float) plain;
        a += w * (pa - a);
        b += w * (pb - b);
    }

    // One of readHistory's slow reads: the Fast kernel or (`down`) pitchDown, Hermite close to the newest sample
    static void readSlow (const History& h, double pos, int64_t now, bool down, float& a, float& b)
    {
        if (! down && pos == std::floor (pos))
        {
            h.read (pos, now, a, b); // the Fast kernel's phase 0 is the sample; pitchDown's is not
            return;
        }
        const auto& slow = bidoo::dsp::ResampleKernel::shared (bidoo::dsp::ResampleQuality::Fast); // made in prepare
        const auto kernelRead = [&] (float& ka, float& kb) {
            if (down)
                h.readFast (pos, 0.0, now, ka, kb); // k = 0 and below kDownBelow: pitchDown
            else
                h.readKernelBlend (slow, pos, now, ka, kb);
        };
        const double kEdge = (down ? bidoo::dsp::StepKernels::kWideTaps : slow.taps()) / 2 + 2;
        const double lag = (double) now - pos;
        if (lag >= 2.0 * kEdge)
        {
            kernelRead (a, b);
            return;
        }
        h.read (pos, now, a, b);
        if (lag <= kEdge)
            return;
        float ka, kb;
        kernelRead (ka, kb);
        const float w = (float) ((lag - kEdge) / kEdge);
        a += w * (ka - a);
        b += w * (kb - b);
    }

    static float curved (float u, float curve) { return std::pow (jlimit (0.0f, 1.0f, u), std::pow (4.0f, (curve - 0.5f) * 2.0f)); }

    // The effects, a header for each family, where their code and comments are:
    // Tape & Vinyl, Stretch, Varispeed: the read head that changes speed (EffectsTape.h)
    void tape (const float* p, const History& h, const Clock& c, float* l, float* r, int n);
    void stretch (const float* p, const History& h, const Clock& c, float* l, float* r, int n);
    double lineUp (const History& h, int64_t now, double natural, double nominal, double latest, int half) const;
    void varispeed (const float* p, const History& h, const Clock& c, float* l, float* r, int n);
    static void readHead (const History& h, double& pos, double rate, int64_t now, float& a, float& b);

    // Pitch and Grain (EffectsPitch.h)
    static float pitchSemitones (const float* p);
    void pitch (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void grain (const float* p, int seed, int slot, const History& h, const Clock& c, float* l, float* r, int n);
    // Crystal: grains of the delay line, reversed or not and transposed, fed back (EffectsPitch.h)
    void crystal (const float* p, int seed, int slot, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n);

    // Crush, Drive and Ring (EffectsDrive.h)
    void crush (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void clearDegrade();
    void degrade (float amount, float gain, float tone, float dcCoeff, const float* inL, const float* inR,
                  float* l, float* r, int n);
    void drive (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void ring (const float* p, const float* inL, const float* inR, float* l, float* r, int n);

    // Delay and the filters: Delay, Filter, Flanger / Chorus, Phaser, Vowel, Tonalizer, Vocoder, Filter Pattern (EffectsFilters.h)
    void delay (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n);
    void delayStyled (int mode, int lastMode, double target, double targetR, float feedback, float toneHz, const float* inL, const float* inR,
                      float* l, float* r, int n);
    // A mode's constants: Normal, Ping-pong and Tape's loop, or a style's (Tape echo, BBD, Diffuse)
    struct DelayStyle
    {
        bool styled = false, pingPong = false, bbd = false, diffuse = false;
        float feedback = 0.0f, tone = 0.0f, hp = 0.0f, drive = 1.0f, undrive = 1.0f;
        double glide = 0.0, wowDepth = 0.0, flutterDepth = 0.0, wowStep = 0.0;
    };
    DelayStyle delayStyle (int mode, double target, double targetR, float fbKnob, float toneHz) const;
    int delayFade (double target, double targetR, float fbKnob, float toneHz, const float* inL, const float* inR, float* l, float* r, int n);
    void dualFilter (bool steep, float hp, float lp, float reso, const float* inL, const float* inR,
                     float* l, float* r, int n);
    void filterFx (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void flanger (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    static constexpr int kPhaserStep = 8; // Phaser: the all-pass coefficient follows its LFO exactly every 8 samples
    void phaser (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n);
    void formants (const float (*table)[3], float v, float shift, float q, const float* inL, const float* inR,
                   float* l, float* r, int n);
    void vowel (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void tonalizer (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void vocoder (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void filterPattern (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n);

    // The capture effects: Reactor, Repeat, Reverser, Slicer, and Gate (EffectsCapture.h)
    void reactor (const float* p, const History& h, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n);
    void repeat (const float* p, const History& h, const Clock& c, float* l, float* r, int n);
    void reverser (const float* p, const History& h, const Clock& c, float* l, float* r, int n);
    void slicer (const float* p, int seed, int slot, const History& h, const Clock& c, float* l, float* r, int n);
    void gate (const float* p, const Clock& c, const float* inL, const float* inR, const float* scL, const float* scR,
               float* l, float* r, int n);

#ifndef BIDOO_DSP_GLITCH_LITE
    // Spectral, the 32-band delay (EffectsSpectral.h)
    void spectralFx (const float* p, int seed, int slot, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n);
#endif

    // Reverb and the spectral kit (Freeze, Smear, Scatter, Spread, Twist, Cascade, Corrupt) (EffectsReverb.h)
    void reverbLofi (float* wl, float* wr, int m);
    void reverbFx (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    static bool isSpectralKit (Fx fx) { return fx >= Fx::Freeze && fx <= Fx::Corrupt; }
    void spectralKitFx (Fx fx, const float* p, int seed, int slot, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n);

#ifndef BIDOO_DSP_GLITCH_LITE
    // Texture, Cross Mod, Resonator and Modal (bidoo-dsp's effects/mutable) (EffectsMutable.h)
    void textureFx (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    static int crossModType (const float* p) { return stepValue (paramDef (Fx::CrossMod, 0), p[0]); }
    void crossModFx (const float* p, const float* inL, const float* inR, const float* sideL, const float* sideR,
                     float* l, float* r, int n);
    static float noteOf (float hz) { return 69.0f + 12.0f * std::log2 (hz * (1.0f / 440.0f)); }
    void resonatorFx (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
    void modalFx (const float* p, const float* inL, const float* inR, float* l, float* r, int n);
#endif

    double sr = 44100.0;
    int xfSamples = 128;
    Tap tap;
    int64_t trigCounter = 0, segStart = 0, lastSlice = -1, chunk = -1;
    double sliceLen = 0.0, segLen = 0.0, repeatFrom = 0.0; // repeatFrom: where Repeat's repeats start
    int repeatIndex = 0;
    float repeatGain = 1.0f, gateEnv = 1.0f;
    int gateStep = -1; // the drawn step playing at the block's end (the Gate page's playhead), -1 outside Drawn
    float gateHpX = 0.0f, gateHpY = 0.0f, gateDet = 0.0f; // the Level gate's detector
    int gateHold = 0;

public:
    GateSettings gateSet; // the slot's drawn steps and Level settings (Slot::process sets it each block)
    float delayOffset = 0.0f; // the Delay's left / right offset (Slot::process sets it each block)
    const bidoo::dsp::HitDetector* hitLog = nullptr; // the input's attacks (F-1545), null: slices on the grid

private:
    bool tapLive = false;

    // Tape, Grain
    double tapePos = 0.0;
    double grainPos[2] {}, grainRate[2] { 1.0, 1.0 };
    int grainLeft[2] {}, grainLen[2] { 1, 1 }, grainWait[2] {};

    // Stretch and Varispeed (their own state: set on the first sample after reset)
    static constexpr int kLineUp = 96; // samples compared per lag at most
    struct StretchGrain
    {
        double pos;
        int age, len, rise; // samples: up over rise, then down over len - rise
    };
    StretchGrain stretchGrain[2] {};
    int stretchWait = 0, cur = 0, varFade = 0, varFadeLen = 1;
    bool headFresh = true;
    int64_t headStart = 0;
    double varPos = 0.0, varRate = 1.0, oldPos = 0.0, oldRate = 1.0;
    bidoo::dsp::GranularPitchShifter pitchGuide, pitchL, pitchR;
    int64_t grainIndex = 0;
    // Crush, Drive, Ring
    float crushPhase = 1.0f, holdL = 0.0f, holdR = 0.0f;
    float dcIn[2] {}, dcOut[2] {}, toneL = 0.0f, toneR = 0.0f;
    // Fold runs at twice the rate: the half-band filters there and back (IirHalfBand's 8 coefficients
    // at 0.040) delay it by about 3.07 samples at any rate, ADAA by a quarter more (half a sample of
    // the doubled rate); the slot delays its dry by the whole samples.
    static constexpr int kDriveFoldFactor = 2, kDriveFoldLatency = 3;
    static constexpr int kDriveDegrade = 7, kDriveDegradeLatency = bidoo::dsp::KaiserBlepCorrector::kHalf;
    // Fold and Tri fold run at twice the rate
    static constexpr bool isFoldCurve (int curve) { return curve == 2 || curve == 6; }
    bidoo::dsp::KaiserBlepCorrector degradeBlep[2];
    float degradePrev[2] {}, degradeHeld[2] {};
    double degradePhase = 1.0;
    bidoo::dsp::AdaaState driveAdaa[2];
    bidoo::dsp::IirShaperOversampler<> driveOs[2];
    int driveCurve = -1;
    double ringPhase[2] {};
    // Delay and the comb filter (and the flanger), the filter, the reverb
    bidoo::dsp::ModDelayLine delayLine[2];
    int delayMax = 0; // the longest delay, samples (3.05 s)
    double combDelay = -1.0, combGlide = 0.004; // the comb's length now (samples; below 0: none yet), its glide per sample
    double delayTime = -1.0, delayTimeR = -1.0;     // the left side's time and the right one's (its offset)
    double delayReadAge = -1.0, delayReadAgeR = -1.0; // the ages delayRead's and delayReadR's weights are for
    int delayFresh = INT_MAX;   // samples pushed into delayLine since it was forgotten (useTail)
    void delayPushed()
    {
        if (delayFresh <= delayLine[0].maxDelay() + 4) // past the line's length: every sample is new
            ++delayFresh;
        else
            delayFresh = INT_MAX;
    }
    FixedRead delayRead, delayReadR;
    // Crystal (in delayLine): the written signal band-limited for the grains' speed above 1, and the
    // loop's high pass (a one-pole low pass taken off), so falling cascades do not pile up below 30 Hz
    bidoo::dsp::UpShiftLowPass crystalLp[2];
    float crystalHp[2] {};
    // Crystal's two grains on one phase (0..1 a grain): the second half a grain behind, so their
    // windows always add up to one, whatever the Splice does meanwhile
    double crystalPhase = 1.0;
    bool crystalHalf = false, crystalOn[2] {};
    // Delay's styles (Tape echo, BBD, Diffuse): the saturation in the loop, its high pass, BBD's second
    // low pass, the heads' wow and flutter (rotating phasors: cos, sin), Diffuse's allpasses
    bidoo::dsp::AdaaState delayAdaa[2];
    float delayHp[2] {}, delayLp2[2] {};
    int delayMode = -1; // the Delay's mode in its last block, -1 after another effect: a change starts the style's loop afresh (F-1889)
    double delayWow[2] { 1.0, 0.0 }, delayFlutter[2] { 1.0, 0.0 };
    // A change of mode while the echo sounds (F-1916, F-1918): both loops run for delayFadeLen samples, on the same
    // line, time and phasors, each with its own filters and saturation; what they read and what they write crossfade.
    // [0] the mode left (delayFadeFrom), [1] the one entered (delayMode), which hands its states back at the end.
    struct DelayLoop
    {
        float tone[2] {}, hp[2] {}, lp2[2] {};
        bidoo::dsp::AdaaState adaa[2];
        bool start = false; // the saturation starts at the first sample's input (F-1889)
    };
    DelayLoop delayLoop[2];
    int delayFadeLen = 960, delayFadeLeft = 0, delayFadeFrom = 0;
    bool delayQuiet = true; // since clearTails nothing has played: the line is silence, a change of mode needs no crossfade
    static constexpr int kDiffuseStages = 4;
    std::vector<float> diffuseBuf[2][kDiffuseStages];
    int diffuseLen[2][kDiffuseStages] {}, diffusePos[2][kDiffuseStages] {};
    Svf svf;
    Svf dualSvf[4]; // the HP+LP types: HP, LP, and the second HP and LP of 24 dB
    int dualSections = 0;     // of dualSvf, run by the last block
    bool formantType = false; // the last block was a Formant type
    bidoo::dsp::reverb::FdnEcoReverb reverb;
    float reverbLoLp[2] {}, reverbLoHold[2] {}, reverbLoPhase = 1.0f; // the LoFi mode
    // Flanger, Phaser (their LFO), Vowel
    double modPhase = 0.0;
    float allpass[12][2] {}, phaserLast[2] {};
    float phaserA[2] {}, phaserSlope[2] {}; // the all-pass coefficient now and its step per sample
    bool phaserLive = false;                 // false: phaserA is not set yet
    Svf formant[3];
    // Reactor
    float reactorFast = 0.0f, reactorSlow = 0.0f;
    int reactorHoldoff = 0;
    bool reactorLooping = false;
    int64_t loopStart = 0;
    // Tonalizer
    bidoo::dsp::ModDelayLine tonalLine[4][2];
    float tonalLp[4][2] {};
    int tonalMax = 0; // the longest comb, samples (25 Hz)
    // the big buffers written since they were last cleared, and those a start from silence asked to clear (Tail bits)
    int tailsDirty = 0, tailsDue = 0;
    // Vocoder
    static constexpr int kVocBands = 16, kVocPiece = 256; // the bank's inputs made a piece at a time (stack buffers)
    static constexpr double kVocAttackMs = 2.0, kVocLevelDb = -30.0; // a sung vowel near its own level (the old bank's, within 3 dB)
    // the bank (96 KB) on the heap, made at the first prepare: in the Effect it made an Engine (eight of them) overflow
    // a 1 MB stack
    std::vector<bidoo::dsp::VocoderBank> vocBank;
    double vocRelease = -1.0e9, vocFormant = -1.0e9; // what the bank was last given (ms, semitones)
    bool vocDue = false; // a start from silence: the bank cleared at its next block
    double sawPhase[4] {};
#ifndef BIDOO_DSP_GLITCH_LITE
    // Texture, Cross Mod, Resonator, Modal
    // (F-067) The vendored code draws from stmlib::Random, one state per thread shared by every user: each effect keeps its own
    // state (noise, seeded noiseSeed at prepare and at a host reset or recovery) and lends it to the generator around its
    // calls (NoiseScope), so a render repeats bit for bit whatever ran before it on the thread.
    struct NoiseScope
    {
        explicit NoiseScope (uint32_t& s) : state (s) { stmlib::Random::Seed (s); }
        ~NoiseScope() { state = stmlib::Random::state(); }
        uint32_t& state;
    };
    uint32_t noise = 0x21u, noiseSeed = 0x21u;
    bidoo::dsp::Texture texture;
    bidoo::dsp::CrossModulator crossMod;
    bidoo::dsp::ResonatorFx resonator;
    bidoo::dsp::ModalFx modal;
#endif
    Fx activeFx = Fx::Off; // the effect the last trigger started
    // Spectral, Filter Pattern
#ifndef BIDOO_DSP_GLITCH_LITE
    SpectralDelay spectral;
#endif
    SpectralFx spectralKit; // Freeze to Corrupt
    float patternFreq = -1.0f; // the cutoff's log, gliding (below 0: not started)
};
} // namespace bidoo::dsp::glitch

// The effects' code, one header for each family (each needs the class above).
#include "EffectsTape.h"
#include "EffectsPitch.h"
#include "EffectsDrive.h"
#include "EffectsFilters.h"
#include "EffectsCapture.h"
#ifndef BIDOO_DSP_GLITCH_LITE
#include "EffectsSpectral.h"
#endif
#include "EffectsReverb.h"
#ifndef BIDOO_DSP_GLITCH_LITE
#include "EffectsMutable.h"
#endif
