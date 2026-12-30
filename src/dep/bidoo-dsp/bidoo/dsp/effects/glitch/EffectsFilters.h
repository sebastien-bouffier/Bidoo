#pragma once

// Delay and the filters: Delay, Filter, Flanger / Chorus, Phaser, Vowel, Tonalizer, Vocoder, Filter Pattern: class Effect's code for them. Effects.h declares the class and includes this header
// at its end; including this one alone brings Effects.h.

#include "Effects.h"

namespace bidoo::dsp::glitch
{
// ---- Delay: synced or free time, feedback through a tone, ping-pong, a tape that warps, or a style ----
inline void Effect::delay (const float* p, const Clock& c, const float* inL, const float* inR, float* l, float* r, int n)
{
    const auto fx = Fx::Delay;
    useTail (kDelayTail);
    // Free above its bottom: milliseconds instead of the synced Time
    const double time = p[4] > 0.0f ? (double) rangeValue (paramDef (fx, 4), p[4]) * 0.001 * sr
                                    : lengthBeats (paramDef (fx, 0), p[0]) * c.samplesPerBeat;
    // the left / right offset (F-1550): one side repeats later, by up to half the time (1/8 and a dotted 1/8)
    const double off = jlimit (-0.5, 0.5, (double) delayOffset);
    const double target = jlimit (16.0, (double) delayMax, off < 0.0 ? time * (1.0 - off) : time);
    const double targetR = jlimit (16.0, (double) delayMax, off > 0.0 ? time * (1.0 + off) : time);
    const float toneHz = rangeValue (paramDef (fx, 3), p[3]);
    // A change of mode while it plays crossfades the two loops (F-1916, F-1918: the read moved at once, Ping-pong
    // crossed the sides at once, Diffuse's allpasses entered or left at once: a click in the repeats); another change
    // during the fade waits for its end. After another effect (-1), or on a start from silence (nothing echoes: the
    // line was cleared), the mode's loop starts afresh at once (F-1889).
    const int want = stepValue (paramDef (fx, 2), p[2]);
    int lastMode = delayMode;
    if (delayMode < 0 || (delayQuiet && want != delayMode))
        delayMode = want;
    else if (delayFadeLeft == 0 && want != delayMode)
    {
        delayFadeFrom = delayMode;
        delayMode = want;
        delayFadeLeft = delayFadeLen;
        for (auto& v : delayLoop)
        {
            for (int ch = 0; ch < 2; ++ch)
            {
                v.tone[ch] = ch == 0 ? toneL : toneR;
                v.hp[ch] = delayHp[ch];
                v.lp2[ch] = delayLp2[ch];
                v.adaa[ch] = delayAdaa[ch];
            }
            v.start = false;
        }
        // the mode entered starts as F-1889 has it: its high pass from nothing after a mode that had none (from one
        // style to another it keeps running), BBD's second low pass from the first one, the saturation at its first
        // input, Diffuse's allpasses from silence (15 KB at 48 kHz, once on a change)
        auto& next = delayLoop[1];
        for (int ch = 0; ch < 2; ++ch)
        {
            if (delayFadeFrom < 3)
                next.hp[ch] = 0.0f;
            next.lp2[ch] = next.tone[ch];
        }
        next.start = true;
        if (want == 5)
            for (int ch = 0; ch < 2; ++ch)
                for (int k = 0; k < kDiffuseStages; ++k)
                {
                    std::fill (diffuseBuf[ch][k].begin(), diffuseBuf[ch][k].end(), 0.0f);
                    diffusePos[ch][k] = 0;
                }
    }
    delayQuiet = false;
    int i0 = 0;
    if (delayFadeLeft > 0)
    {
        i0 = delayFade (target, targetR, p[1], toneHz, inL, inR, l, r, n);
        lastMode = delayMode; // the rest of the block: the mode entered, on the states the fade handed back
        if (i0 == n)
            return;
    }
    const int mode = delayMode;
    if (mode >= 3)
    {
        delayStyled (mode, lastMode, target, targetR, p[1], toneHz, inL + i0, inR + i0, l + i0, r + i0, n - i0);
        return;
    }
    const DelayStyle st = delayStyle (mode, target, targetR, p[1], toneHz);
    const float feedback = st.feedback, tone = st.tone;
    const double glide = st.glide;
    if (delayTime < 0.0)
        delayTime = target;
    if (delayTimeR < 0.0)
        delayTimeR = targetR;
    for (int i = i0; i < n; ++i)
    {
        delayTime += glide * (target - delayTime);
        if (std::abs (target - delayTime) < 1.0e-6)
            delayTime = target; // settled: the read's weights stay as they are
        delayTimeR += glide * (targetR - delayTimeR);
        if (std::abs (targetR - delayTimeR) < 1.0e-6)
            delayTimeR = targetR;
        // delayTime after the sample was written: delayTime - 1 behind the newest one.
        // 6-point Lagrange (F-1012): Hermite's high loss compounded on every pass of the feedback.
        // Its weights are worked out again only while the time moves.
        const double age = delayTime - 1.0, ageR = delayTimeR - 1.0;
        if (age != delayReadAge)
        {
            delayRead = FixedRead (age);
            delayReadAge = age;
        }
        if (ageR != delayReadAgeR)
        {
            delayReadR = FixedRead (ageR);
            delayReadAgeR = ageR;
        }
        const float dl = delayRead.read (delayLine[0], delayFresh), dr = delayReadR.read (delayLine[1], delayFresh);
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

// Tape echo, BBD and Diffuse: stereo, their saturation in the loop (first-order ADAA on the tanh table:
// what it adds above Nyquist does not fold back, pass after pass), a high pass there so the lows do
// not pile up, and a feedback that reaches 105 %: near the top the echoes hold at the saturation (a
// tape echo's runaway). The loop reads half a sample sooner for ADAA's half-sample delay.
//   Tape echo: the heads' wow (0.55 Hz) and flutter (6.3 Hz) move the read by a share of the time
//              (the tape's speed), the sides in quadrature; a time change bends the pitch (0.25 s).
//   BBD:       darker as the time grows (a 4096-stage line's clock: a second low pass at
//              1024 / seconds, capped by Tone), a slow chorus wobble, a harder drive.
//   Diffuse:   four allpasses per side in the loop: each repeat smears a little more into a wash.
// `lastMode`: the mode in the last block, -1 after another effect. On a change the loop's own states keep nothing of
// the last time this style played (F-1889): the saturation's ADAA starts at the first sample's input (its stale input
// gave a click: the mean of the tanh between the two), BBD's second low pass from the first one (continuous with a
// style that had none), Diffuse's allpasses from silence. The high pass starts from nothing after Normal, Ping-pong,
// Tape or another effect (they had none); from one style to another it keeps running: zeroing it put the loop's low
// part back into the feedback at once, a step heard one echo later.
inline void Effect::delayStyled (int mode, int lastMode, double target, double targetR, float fbKnob, float toneHz, const float* inL,
                                 const float* inR, float* l, float* r, int n)
{
    const DelayStyle st = delayStyle (mode, target, targetR, fbKnob, toneHz);
    const bool bbd = st.bbd, diffuse = st.diffuse;
    bool fresh = mode != lastMode;
    const float feedback = st.feedback, tone = st.tone, hp = st.hp, drive = st.drive, undrive = st.undrive;
    const double glide = st.glide, wowDepth = st.wowDepth, flutterDepth = st.flutterDepth;
    const double wowStep = st.wowStep, flutterStep = Pi<double>::twoPi * 6.3 / sr;
    const double wc = std::cos (wowStep), ws = std::sin (wowStep), fc = std::cos (flutterStep), fs = std::sin (flutterStep);
    constexpr float kAllpass = 0.55f;
    const AdaaTanhTable<128> shape;
    if (delayTime < 0.0)
        delayTime = target;
    if (delayTimeR < 0.0)
        delayTimeR = targetR;
    const float* ins[2] = { inL, inR };
    float* outs[2] = { l, r };
    if (fresh)
    {
        if (lastMode < 3)
            delayHp[0] = delayHp[1] = 0.0f;
        delayLp2[0] = toneL;
        delayLp2[1] = toneR;
        if (diffuse)
            for (int ch = 0; ch < 2; ++ch) // 15 KB at 48 kHz (60 at 192 kHz), once on a change
                for (int k = 0; k < kDiffuseStages; ++k)
                {
                    std::fill (diffuseBuf[ch][k].begin(), diffuseBuf[ch][k].end(), 0.0f);
                    diffusePos[ch][k] = 0;
                }
    }
    for (int i = 0; i < n; ++i)
    {
        delayTime += glide * (target - delayTime);
        if (std::abs (target - delayTime) < 1.0e-6)
            delayTime = target;
        delayTimeR += glide * (targetR - delayTimeR);
        if (std::abs (targetR - delayTimeR) < 1.0e-6)
            delayTimeR = targetR;
        double mod[2] = { 0.0, 0.0 };
        if (wowDepth > 0.0)
        {
            const double w0 = delayWow[0] * wc - delayWow[1] * ws, w1 = delayWow[1] * wc + delayWow[0] * ws;
            delayWow[0] = w0;
            delayWow[1] = w1;
            const double f0 = delayFlutter[0] * fc - delayFlutter[1] * fs, f1 = delayFlutter[1] * fc + delayFlutter[0] * fs;
            delayFlutter[0] = f0;
            delayFlutter[1] = f1;
            mod[0] = wowDepth * w1 + flutterDepth * f1; // the left head: sines
            mod[1] = wowDepth * w0 + flutterDepth * f0; // the right one: cosines
        }
        float wet[2];
        for (int ch = 0; ch < 2; ++ch)
        {
            const double age = jlimit (0.0, (double) delayMax - 1.0, (ch == 0 ? delayTime : delayTimeR) * (1.0 + mod[ch]) - 1.5);
            const FixedRead head (age);
            const float d = head.read (delayLine[ch], delayFresh);
            wet[ch] = d;
            float& lp = ch == 0 ? toneL : toneR;
            lp += tone * (d - lp);
            float x = lp;
            if (bbd)
                x = delayLp2[ch] += tone * (x - delayLp2[ch]);
            delayHp[ch] += hp * (x - delayHp[ch]);
            x -= delayHp[ch];
            if (diffuse)
                for (int k = 0; k < kDiffuseStages; ++k)
                {
                    float* b = diffuseBuf[ch][k].data();
                    int& pos = diffusePos[ch][k];
                    const float z = b[pos], v = x + kAllpass * z;
                    b[pos] = v;
                    x = z - kAllpass * v;
                    if (++pos == diffuseLen[ch][k])
                        pos = 0;
                }
            const float w = ins[ch][i] + x * feedback;
            if (fresh)
                delayAdaa[ch].startAt ((double) (w * drive)); // its first output: the curve itself
            delayLine[ch].push ((float) adaa<1> (delayAdaa[ch], (double) (w * drive), shape) * undrive);
        }
        fresh = false;
        delayPushed();
        for (int ch = 0; ch < 2; ++ch)
            outs[ch][i] = ins[ch][i] + wet[ch];
    }
    // the phasors back on the unit circle (rounding would let them grow or shrink)
    const double wn = 1.0 / std::sqrt (delayWow[0] * delayWow[0] + delayWow[1] * delayWow[1]);
    const double fn = 1.0 / std::sqrt (delayFlutter[0] * delayFlutter[0] + delayFlutter[1] * delayFlutter[1]);
    delayWow[0] *= wn;
    delayWow[1] *= wn;
    delayFlutter[0] *= fn;
    delayFlutter[1] *= fn;
}

// A mode's constants. Normal, Ping-pong, Tape: the feedback to 95 %, the tone, the time's glide (Tape's slow enough
// to bend the pitch). The styles: see delayStyled.
inline Effect::DelayStyle Effect::delayStyle (int mode, double target, double targetR, float fbKnob, float toneHz) const
{
    DelayStyle s;
    s.styled = mode >= 3;
    s.pingPong = mode == 1;
    s.bbd = mode == 4;
    s.diffuse = mode == 5;
    if (! s.styled)
    {
        s.feedback = fbKnob * 0.95f;
        s.tone = 1.0f - std::exp (-Pi<float>::twoPi * toneHz / (float) sr);
        // a time change glides: quickly, or slowly enough to bend the pitch (Tape)
        s.glide = 1.0 - std::exp (-1.0 / ((mode == 2 ? 0.25 : 0.01) * sr));
        return s;
    }
    const bool tapeEcho = mode == 3, bbd = s.bbd;
    s.feedback = fbKnob * 1.05f;
    s.glide = 1.0 - std::exp (-1.0 / ((tapeEcho ? 0.25 : bbd ? 0.1 : 0.01) * sr));
    if (bbd)
        toneHz = jmin (toneHz, jlimit (800.0f, 20000.0f, (float) (1024.0 * sr / jmax (target, targetR))));
    s.tone = 1.0f - std::exp (-Pi<float>::twoPi * jmin (toneHz, 0.45f * (float) sr) / (float) sr);
    s.hp = 1.0f - std::exp (-Pi<float>::twoPi * (tapeEcho ? 60.0f : bbd ? 120.0f : 40.0f) / (float) sr);
    s.drive = tapeEcho ? 0.9f : bbd ? 1.3f : 0.6f;
    s.undrive = 1.0f / s.drive;
    s.wowDepth = tapeEcho ? 0.0025 : bbd ? 0.0012 : 0.0;
    s.flutterDepth = tapeEcho ? 0.00012 : 0.0;
    s.wowStep = Pi<double>::twoPi * (bbd ? 0.4 : 0.55) / sr;
    return s;
}

// The crossfade of a change of mode (F-1916, F-1918): the mode left and the one entered both run, each with its own
// filters and saturation, on the same line, time (the new mode's glide) and phasors (the speed of the new mode's wow,
// else the old one's); what they read and what they write crossfade over delayFadeLen samples, so the read head, the
// sides' crossing and the allpasses move gradually. Diffuse entering also fills its allpasses gradually (its input
// rises over the first half): their echoes come out from silence instead of at once. Returns the samples it played;
// at its end the mode entered gets its states back for the steady loops. Twice a loop's work, only during the fade.
inline int Effect::delayFade (double target, double targetR, float fbKnob, float toneHz, const float* inL, const float* inR, float* l,
                              float* r, int n)
{
    const DelayStyle st[2] = { delayStyle (delayFadeFrom, target, targetR, fbKnob, toneHz),
                               delayStyle (delayMode, target, targetR, fbKnob, toneHz) };
    const double glide = st[1].glide;
    const bool turn = st[0].wowDepth > 0.0 || st[1].wowDepth > 0.0;
    const double wowStep = st[1].wowDepth > 0.0 ? st[1].wowStep : st[0].wowStep, flutterStep = Pi<double>::twoPi * 6.3 / sr;
    const double wc = std::cos (wowStep), ws = std::sin (wowStep), fc = std::cos (flutterStep), fs = std::sin (flutterStep);
    constexpr float kAllpass = 0.55f;
    const AdaaTanhTable<128> shape;
    if (delayTime < 0.0)
        delayTime = target;
    if (delayTimeR < 0.0)
        delayTimeR = targetR;
    const int m = jmin (n, delayFadeLeft);
    for (int i = 0; i < m; ++i)
    {
        delayTime += glide * (target - delayTime);
        if (std::abs (target - delayTime) < 1.0e-6)
            delayTime = target;
        delayTimeR += glide * (targetR - delayTimeR);
        if (std::abs (targetR - delayTimeR) < 1.0e-6)
            delayTimeR = targetR;
        if (turn)
        {
            const double w0 = delayWow[0] * wc - delayWow[1] * ws, w1 = delayWow[1] * wc + delayWow[0] * ws;
            delayWow[0] = w0;
            delayWow[1] = w1;
            const double f0 = delayFlutter[0] * fc - delayFlutter[1] * fs, f1 = delayFlutter[1] * fc + delayFlutter[0] * fs;
            delayFlutter[0] = f0;
            delayFlutter[1] = f1;
        }
        const float g = (float) (delayFadeLen - delayFadeLeft + 1) / (float) delayFadeLen;
        --delayFadeLeft;
        const float in[2] = { inL[i], inR[i] };
        const double times[2] = { delayTime, delayTimeR };
        float wet[2][2], push[2][2];
        for (int v = 0; v < 2; ++v)
        {
            const DelayStyle& s = st[v];
            DelayLoop& loop = delayLoop[v];
            if (! s.styled)
            {
                for (int ch = 0; ch < 2; ++ch)
                {
                    const FixedRead head (times[ch] - 1.0);
                    wet[v][ch] = head.read (delayLine[ch], delayFresh);
                    loop.tone[ch] += s.tone * (wet[v][ch] - loop.tone[ch]);
                }
                push[v][0] = (s.pingPong ? 0.5f * (in[0] + in[1]) : in[0]) + (s.pingPong ? loop.tone[1] : loop.tone[0]) * s.feedback;
                push[v][1] = (s.pingPong ? 0.0f : in[1]) + (s.pingPong ? loop.tone[0] : loop.tone[1]) * s.feedback;
                continue;
            }
            for (int ch = 0; ch < 2; ++ch)
            {
                // the left head on the sines, the right one on the cosines
                const double mod = s.wowDepth * delayWow[1 - ch] + s.flutterDepth * delayFlutter[1 - ch];
                const FixedRead head (jlimit (0.0, (double) delayMax - 1.0, times[ch] * (1.0 + mod) - 1.5));
                const float d = head.read (delayLine[ch], delayFresh);
                wet[v][ch] = d;
                loop.tone[ch] += s.tone * (d - loop.tone[ch]);
                float x = loop.tone[ch];
                if (s.bbd)
                    x = loop.lp2[ch] += s.tone * (x - loop.lp2[ch]);
                loop.hp[ch] += s.hp * (x - loop.hp[ch]);
                x -= loop.hp[ch];
                if (s.diffuse)
                {
                    if (v == 1)
                        x *= jmin (1.0f, 2.0f * g);
                    for (int k = 0; k < kDiffuseStages; ++k)
                    {
                        float* b = diffuseBuf[ch][k].data();
                        int& pos = diffusePos[ch][k];
                        const float z = b[pos], u = x + kAllpass * z;
                        b[pos] = u;
                        x = z - kAllpass * u;
                        if (++pos == diffuseLen[ch][k])
                            pos = 0;
                    }
                }
                const float w = in[ch] + x * s.feedback;
                if (loop.start)
                    loop.adaa[ch].startAt ((double) (w * s.drive));
                push[v][ch] = (float) adaa<1> (loop.adaa[ch], (double) (w * s.drive), shape) * s.undrive;
            }
            loop.start = false;
        }
        for (int ch = 0; ch < 2; ++ch)
            delayLine[ch].push ((1.0f - g) * push[0][ch] + g * push[1][ch]);
        delayPushed();
        l[i] = in[0] + (1.0f - g) * wet[0][0] + g * wet[1][0];
        r[i] = in[1] + (1.0f - g) * wet[0][1] + g * wet[1][1];
    }
    if (delayFadeLeft == 0)
    {
        const DelayLoop& next = delayLoop[1];
        toneL = next.tone[0];
        toneR = next.tone[1];
        for (int ch = 0; ch < 2; ++ch)
        {
            delayHp[ch] = next.hp[ch];
            delayLp2[ch] = next.lp2[ch];
            delayAdaa[ch] = next.adaa[ch];
        }
    }
    if (turn)
    {
        const double wn = 1.0 / std::sqrt (delayWow[0] * delayWow[0] + delayWow[1] * delayWow[1]);
        const double fn = 1.0 / std::sqrt (delayFlutter[0] * delayFlutter[0] + delayFlutter[1] * delayFlutter[1]);
        delayWow[0] *= wn;
        delayWow[1] *= wn;
        delayFlutter[0] *= fn;
        delayFlutter[1] *= fn;
    }
    return m;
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
