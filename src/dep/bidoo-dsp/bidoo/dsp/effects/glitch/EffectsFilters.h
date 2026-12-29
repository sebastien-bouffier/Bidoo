#pragma once

// Delay and the filters: Delay, Filter, Flanger / Chorus, Phaser, Vowel, Tonalizer, Vocoder, Filter Pattern: class Effect's code for them. Effects.h declares the class and includes this header
// at its end; including this one alone brings Effects.h.

#include "Effects.h"

namespace bidoo::dsp::glitch
{
// ---- Delay: synced time, feedback through a tone, ping-pong or a tape that warps ----
inline void Effect::delay (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Delay;
    useTail (kDelayTail);
    const double target = jlimit (16.0, (double) delayMax, lengthBeats (paramDef (fx, 0), p[0]) * c.samplesPerBeat);
    const float feedback = p[1] * 0.95f;
    const int mode = stepValue (paramDef (fx, 2), p[2]);
    const float tone = 1.0f - std::exp (-Pi<float>::twoPi * rangeValue (paramDef (fx, 3), p[3]) / (float) sr);
    // a time change glides: quickly, or slowly enough to bend the pitch (Tape)
    const double glide = 1.0 - std::exp (-1.0 / ((mode == 2 ? 0.25 : 0.01) * sr));
    if (delayTime < 0.0)
        delayTime = target;
    for (int i = 0; i < n; ++i)
    {
        delayTime += glide * (target - delayTime);
        if (std::abs (target - delayTime) < 1.0e-6)
            delayTime = target; // settled: the read's weights stay as they are
        // delayTime after the sample was written: delayTime - 1 behind the newest one.
        // 6-point Lagrange (F-1012): Hermite's high loss compounded on every pass of the feedback.
        // Its weights are worked out again only while the time moves.
        const double age = delayTime - 1.0;
        if (age != delayReadAge)
        {
            delayRead = FixedRead (age);
            delayReadAge = age;
        }
        const float dl = delayRead.read (delayLine[0], delayFresh), dr = delayRead.read (delayLine[1], delayFresh);
        toneL += tone * (dl - toneL);
        toneR += tone * (dr - toneR);
        const float fbL = mode == 1 ? toneR : toneL, fbR = mode == 1 ? toneL : toneR;
        const float sendL = mode == 1 ? 0.5f * (inL[i] + inR[i]) : inL[i];
        delayLine[0].push (sendL + fbL * feedback);
        delayLine[1].push ((mode == 1 ? 0.0f : inR[i]) + fbR * feedback);
        delayPushed();
        l[i] = inL[i] + dl;
        r[i] = inR[i] + dr;
    }
}

// ---- Filter: resonant low / high / band pass, notch, or a comb tuned to the cutoff ----
// HP+LP: a high pass at Cutoff into a low pass at LP Cut; 24 dB: two sections each (Butterworth
// at no resonance, the second one resonant)
inline void Effect::dualFilter (bool steep, float hp, float lp, float reso, const float* inL, const float* inR,
                                float* l, float* r, int n)
{
    const float q = reso * reso * 13.0f;
    const float q0 = steep ? 0.5412f : 0.7071f + q, q1 = 1.3066f + q;
    dualSvf[0].set (hp, q0, sr);
    dualSvf[1].set (lp, q0, sr);
    if (steep)
    {
        dualSvf[2].set (hp, q1, sr);
        dualSvf[3].set (lp, q1, sr);
    }
    float* outs[2] = { l, r };
    const float* ins[2] = { inL, inR };
    for (int i = 0; i < n; ++i)
        for (int ch = 0; ch < 2; ++ch)
        {
            float v = dualSvf[1].tick (ch, dualSvf[0].tick (ch, ins[ch][i], 2), 1);
            if (steep)
                v = dualSvf[3].tick (ch, dualSvf[2].tick (ch, v, 2), 1);
            outs[ch][i] = v;
        }
}

inline void Effect::filterFx (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Filter;
    const int type = stepValue (paramDef (fx, 0), p[0]);
    const float cutoff = rangeValue (paramDef (fx, 1), p[1]);
    const float reso = p[2];
    // sections that did not run in the last block start from silence, not from an old ring
    const int sections = type == 5 ? 2 : type == 6 ? 4 : 0;
    for (int k = dualSections; k < sections; ++k)
        dualSvf[k].reset();
    dualSections = sections;
    if (type >= 8 && ! formantType)
        for (auto& f : formant)
            f.reset();
    formantType = type >= 8;
    if (type == 5 || type == 6)
    {
        combDelay = -1.0;
        dualFilter (type == 6, cutoff, rangeValue (paramDef (fx, 3), p[3]), reso, inL, inR, l, r, n);
        return;
    }
    if (type >= 8)
    {
        // Cutoff walks through the vowels A, E, I, O, U (B: a higher voice's)
        static const float table[2][5][3] = { { { 730, 1090, 2440 }, { 530, 1840, 2480 }, { 270, 2290, 3010 },
                                                { 570, 840, 2410 }, { 300, 870, 2240 } },
                                              { { 850, 1220, 2810 }, { 610, 2330, 2990 }, { 310, 2790, 3310 },
                                                { 590, 920, 2710 }, { 370, 950, 2670 } } };
        combDelay = -1.0;
        formants (table[type - 8], jlimit (0.0f, 1.0f, p[1]) * 4.0f, 1.0f, 2.0f + reso * reso * 18.0f, inL, inR, l, r, n);
        return;
    }
    if (type < 4)
    {
        svf.set (cutoff, 0.5f + reso * reso * 14.0f, sr);
        combDelay = -1.0; // back to the comb: its length taken as it is then
        for (int i = 0; i < n; ++i)
        {
            l[i] = svf.tick (0, inL[i], type + 1);
            r[i] = svf.tick (1, inR[i], type + 1);
        }
        return;
    }
    useTail (kDelayTail);
    const double d = jlimit (2.0, (double) delayMax, sr / cutoff);
    // Comb minus: the feedback inverted (resonances at the odd multiples of half the cutoff)
    const float fb = type == 7 ? reso * -0.97f : reso * 0.97f;
    const float level = 1.0f - std::abs (fb) * 0.5f;
    if (combDelay < 0.0 || std::abs (d - combDelay) < 1.0e-4)
        combDelay = d;
    const bool gliding = combDelay != d;
    // Still: one read position for the block. A new length (the cutoff moved): the length glides there
    // (a 5 ms one-pole), read afresh every sample, so the comb does not click; a big jump bends the
    // pitch briefly on the way, as a tape's head would.
    FixedRead tap (combDelay - 1.0); // d after the sample was written
    for (int i = 0; i < n; ++i)
    {
        if (gliding)
        {
            combDelay += combGlide * (d - combDelay);
            if (std::abs (d - combDelay) < 1.0e-4)
                combDelay = d;
            tap = FixedRead (combDelay - 1.0);
        }
        float y[2];
        for (int ch = 0; ch < 2; ++ch)
        {
            y[ch] = (ch == 0 ? inL[i] : inR[i]) + fb * tap.read (delayLine[ch], delayFresh);
            delayLine[ch].push (y[ch]);
        }
        delayPushed();
        l[i] = y[0] * level;
        r[i] = y[1] * level;
    }
}

// ---- Flanger / Chorus: a short delay swept by an LFO (one per side, spread apart) ----
inline void Effect::flanger (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Flanger;
    const bool chorus = stepValue (paramDef (fx, 0), p[0]) == 1;
    const double rate = rangeValue (paramDef (fx, 1), p[1]);
    const float depth = p[2], feedback = chorus ? 0.0f : p[3] * 0.9f, spread = p[4] * 0.5f;
    useTail (kDelayTail);
    const float centreMs = chorus ? 15.0f : 3.0f, sweepMs = chorus ? 10.0f * depth : 2.8f * depth;
    const float* ins[2] = { inL, inR };
    float* outs[2] = { l, r };
    for (int i = 0; i < n; ++i)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            const float lfo = std::sin ((float) (modPhase + (ch == 1 ? spread : 0.0f)) * Pi<float>::twoPi);
            const double d = jlimit (2.0, (double) delayMax, (double) (centreMs + sweepMs * lfo) * 0.001 * sr);
            const float age = (float) (d - 1.0); // d after the sample was written
            const int whole = (int) age;
            const float delayed = hermiteAt (delayLine[ch], whole, age - (float) whole, delayFresh);
            delayLine[ch].push (ins[ch][i] + feedback * delayed);
            outs[ch][i] = 0.7f * (ins[ch][i] + delayed);
        }
        delayPushed();
        modPhase += rate / sr;
        modPhase -= std::floor (modPhase);
    }
}

// ---- Phaser: swept all-pass stages with feedback ----
// The all-pass coefficient follows the LFO exactly every kPhaserStep samples of the history's
// counter (so whatever the buffer size) and in a straight line between: the sine, power and
// tangent once per step instead of every sample.
inline void Effect::phaser (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Phaser;
    const double rate = rangeValue (paramDef (fx, 0), p[0]);
    const float depth = p[1], feedback = p[2] * 0.9f;
    const int stages = std::array<int, 4> { 4, 6, 8, 12 }[(size_t) stepValue (paramDef (fx, 3), p[3])];
    const float centre = rangeValue (paramDef (fx, 4), p[4]);
    const double inc = rate / sr;
    const float* ins[2] = { inL, inR };
    float* outs[2] = { l, r };
    auto coefficient = [&] (double phase, int ch)
    {
        const float lfo = std::sin ((float) (phase + (ch == 1 ? 0.25 : 0.0)) * Pi<float>::twoPi);
        const float f = jlimit (20.0f, (float) sr * 0.45f, centre * std::pow (2.0f, depth * 2.0f * lfo));
        const float t = std::tan (Pi<float>::pi * f / (float) sr);
        return (t - 1.0f) / (t + 1.0f);
    };
    for (int i = 0; i < n; ++i)
    {
        const auto into = (int) ((c.counter + i) & (kPhaserStep - 1));
        if (into == 0 || ! phaserLive)
        {
            // the next point on the step grid: the LFO's value there, reached in a line from now
            const int left = kPhaserStep - into;
            for (int ch = 0; ch < 2; ++ch)
            {
                if (! phaserLive)
                    phaserA[ch] = coefficient (modPhase, ch);
                phaserSlope[ch] = (coefficient (modPhase + left * inc, ch) - phaserA[ch]) / (float) left;
            }
            phaserLive = true;
        }
        for (int ch = 0; ch < 2; ++ch)
        {
            const float a = phaserA[ch];
            phaserA[ch] += phaserSlope[ch];
            float x = ins[ch][i] + feedback * phaserLast[ch];
            for (int s = 0; s < stages; ++s)
            {
                // first-order all-pass: y = a x + z, z = x - a y
                const float y = a * x + allpass[s][ch];
                allpass[s][ch] = x - a * y;
                x = y;
            }
            phaserLast[ch] = x;
            outs[ch][i] = 0.5f * (ins[ch][i] + x);
        }
        modPhase += rate / sr;
        modPhase -= std::floor (modPhase);
    }
}

// The formant bank of Vowel and of the Filter's formant types: table[vowel][formant], v = 0..4
inline void Effect::formants (const float (*table)[3], float v, float shift, float q, const float* inL, const float* inR,
                              float* l, float* r, int n)
{
    const int a = jlimit (0, 4, (int) v), b = jmin (4, a + 1);
    const float t = v - (float) a;
    static const float gains[3] = { 1.0f, 0.7f, 0.45f };
    for (int k = 0; k < 3; ++k)
        formant[k].set ((table[a][k] + (table[b][k] - table[a][k]) * t) * shift, q, sr);
    for (int i = 0; i < n; ++i)
    {
        float yl = 0.0f, yr = 0.0f;
        for (int k = 0; k < 3; ++k)
        {
            yl += gains[k] * formant[k].tick (0, inL[i], 3);
            yr += gains[k] * formant[k].tick (1, inR[i], 3);
        }
        l[i] = yl * q * 0.9f; // narrow bands pass little: brought back to about the input's level
        r[i] = yr * q * 0.9f;
    }
}

// ---- Vowel: three band passes on the formants of A, E, I, O, U (gliding between them) ----
inline void Effect::vowel (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Vowel;
    static const float table[5][3] = { { 730, 1090, 2440 }, { 530, 1840, 2480 }, { 270, 2290, 3010 },
                                       { 570, 840, 2410 }, { 300, 870, 2240 } };
    const float v = rangeValue (paramDef (fx, 0), p[0]);
    const float shift = (float) semitonesToRatio (semitoneValue (paramDef (fx, 2), p[2]));
    const float q = 2.0f + p[1] * p[1] * 18.0f;
    formants (table, v, shift, q, inL, inR, l, r, n);
}


// ---- Tonalizer: comb resonators tuned to the notes of a chord ----
inline void Effect::tonalizer (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Tonalizer;
    const int root = stepValue (paramDef (fx, 0), p[0]);
    const auto& chord = chordNotes()[(size_t) stepValue (paramDef (fx, 1), p[1])];
    const int octave = countValue (paramDef (fx, 2), p[2]);
    const float fb = 0.5f + 0.48f * p[3];
    const float damp = 1.0f - std::exp (-Pi<float>::twoPi * rangeValue (paramDef (fx, 4), p[4]) / (float) sr);
    useTail (kTonalTail);
    FixedRead taps[4];
    for (int v = 0; v < 4; ++v)
    {
        const double midi = 12.0 * (octave + 1) + root + chord[(size_t) v];
        const double d = jlimit (2.0, (double) tonalMax, sr / (440.0 * std::pow (2.0, (midi - 69.0) / 12.0)));
        taps[v] = FixedRead (d - 1.0); // d after the sample was written
    }
    const float* ins[2] = { inL, inR };
    float* outs[2] = { l, r };
    for (int i = 0; i < n; ++i)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            float sum = 0.0f;
            for (int v = 0; v < 4; ++v)
            {
                auto& b = tonalLine[v][ch];
                const float d = taps[v].read (b);
                tonalLp[v][ch] += damp * (d - tonalLp[v][ch]);
                const float y = ins[ch][i] * 0.25f + fb * tonalLp[v][ch];
                b.push (y);
                sum += y;
            }
            outs[ch][i] = sum * 0.8f;
        }
    }
}

// ---- Vocoder: sixteen bands of the input, played by a chord of saws ----
inline void Effect::vocoder (const float* p, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Vocoder;
    const int root = stepValue (paramDef (fx, 0), p[0]);
    const auto& chord = chordNotes()[(size_t) stepValue (paramDef (fx, 1), p[1])];
    const int octave = countValue (paramDef (fx, 2), p[2]);
    const float release = 1.0f - std::exp (-1.0f / (rangeValue (paramDef (fx, 3), p[3]) * 0.001f * (float) sr));
    const float attack = 1.0f - std::exp (-1.0f / (0.002f * (float) sr));
    const float formantShift = (float) semitonesToRatio (semitoneValue (paramDef (fx, 4), p[4]));
    if (std::abs (formantShift - vocShift) > 1.0e-4f || ! vocReady)
    {
        for (int k = 0; k < kVocBands; ++k)
        {
            // 100 Hz .. 8 kHz, 0.42 octave apart; Q 3.4 is a bandwidth of that spacing, so the bands
            // meet near -3 dB (at Q 6 the summed response rippled 7 dB, notes between bands sank)
            const float f = 100.0f * std::pow (80.0f, (float) k / (float) (kVocBands - 1));
            vocAnalysis[k].set (f, kVocQ, sr);
            vocSynthesis[k].set (jmin ((float) sr * 0.45f, f * formantShift), kVocQ, sr);
        }
        vocShift = formantShift;
        vocReady = true;
    }
    double inc[4];
    for (int v = 0; v < 4; ++v)
        inc[v] = 440.0 * std::pow (2.0, (12.0 * (octave + 1) + root + chord[(size_t) v] - 69.0) / 12.0) / sr;
    for (int i = 0; i < n; ++i)
    {
        // the carrier: four band-limited saws (polyBLEP)
        float carrier = 0.0f;
        for (int v = 0; v < 4; ++v)
        {
            double& ph = sawPhase[v];
            const double dt = inc[v];
            double blep = 0.0;
            if (ph < dt)
            {
                const double t = ph / dt;
                blep = t + t - t * t - 1.0;
            }
            else if (ph > 1.0 - dt)
            {
                const double t = (ph - 1.0) / dt;
                blep = t * t + t + t + 1.0;
            }
            const float s = (float) (2.0 * ph - 1.0 - blep);
            carrier += s * 0.25f;
            ph += dt;
            ph -= std::floor (ph);
        }
        const float x = 0.5f * (inL[i] + inR[i]);
        float y = 0.0f;
        for (int k = 0; k < kVocBands; ++k)
        {
            const float band = std::abs (vocAnalysis[k].tick (0, x, 3));
            vocEnv[k] += (band > vocEnv[k] ? attack : release) * (band - vocEnv[k]);
            y += vocSynthesis[k].tick (0, carrier, 3) * vocEnv[k];
        }
        l[i] = r[i] = y * 3.0f; // the wider bands pass 5 to 7 dB more (was 6 at Q 6): about the same level
    }
}

// ---- Filter Pattern: the cutoff steps through a pattern on the grid (from 60 Hz up Range
// octaves), gliding over 2 ms; the coefficients every 8 samples of the history's counter ----
inline void Effect::filterPattern (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::FilterPattern;
    const char* pattern = filterPatterns()[(size_t) (countValue (paramDef (fx, 0), p[0]) - 1)];
    const double beats = lengthBeats (paramDef (fx, 1), p[1]);
    const float octaves = rangeValue (paramDef (fx, 2), p[2]);
    const float q = 0.6f + p[3] * p[3] * 12.0f;
    const int mode = std::array<int, 3> { 1, 3, 2 }[(size_t) stepValue (paramDef (fx, 4), p[4])];
    const float glide = 1.0f - std::exp (-1.0f / (0.002f * (float) sr));
    for (int i = 0; i < n; ++i)
    {
        const auto step = (int64_t) std::floor (c.posAt (i) / beats + 1.0e-9);
        const char digit = pattern[(size_t) (((step % 16) + 16) % 16)];
        const float level = (float) hexDigitValue (digit) / 15.0f;
        const float target = std::log (60.0f) + level * octaves * 0.6931472f; // ln 2
        patternFreq = patternFreq < 0.0f ? target : patternFreq + glide * (target - patternFreq);
        if (((c.counter + i) & 7) == 0)
            svf.set (std::exp (patternFreq), q, sr);
        l[i] = svf.tick (0, inL[i], mode);
        r[i] = svf.tick (1, inR[i], mode);
    }
}
} // namespace bidoo::dsp::glitch
