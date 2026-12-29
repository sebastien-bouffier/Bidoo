#pragma once

// The diode ladder of the classic silver acid box (TB-303), as a dedicated model: four coupled stages, the first
// capacitor half the others, a resonance loop with its coupling capacitors, and the coupling capacitors around the
// ladder that make its bass. Written from Tim Stinchcombe's published analysis ("Diode ladder filters", 2009 update,
// timstinchcombe.co.uk, pages diode and diode2):
//
//   core:  1 / (s^4 + 2^(11/4) s^3 + 10 sqrt 2 s^2 + 2^(13/4) s + 1), s normalised to wc
//          poles -3.24, -2.33, -1.04, -0.13: one far below the others, hence the soft slope that is so often called
//          18 dB/oct while the true asymptote is 24
//   whole: 1.06 s^3 (s + 109.9) (s + 34) (s + 7.41)
//          / [core x (s + 97.5)(s + 38.5)(s + 4.45)(s + 578.1)(s + 20)(s + 7.41) + 18.7 k s^4 (s + 46.5)(s + 4.40)]
//          (s in rad/s, k the resonance 0..1)
//
// What this is structurally: dividing through by the six poles gives the two chains below, the first on the signal
// (`A`), the second in the feedback (`F`), and y = A x / (core + 18.7 k F). F goes to 1 well above 100 Hz, where the
// loop is the plain core, whose phase turns by 180 degrees at wc 2^(1/4) = sqrt 2 wa, with a gain of 1 / 17: 17 is the
// loop gain at which the core would oscillate. Under 100 Hz F takes the feedback away, so resonance thins everything
// above the coupling corner (by 1 + K) and leaves the deep bass alone, with the second low peak Stinchcombe describes.
//
// The small-signal core is the same thing as a passive RC ladder (s^4 + 8 s^3 + 20 s^2 + 16 s + 2 in wa = 1 / (2 a C), a
// = 2 Vt / I), with one end stage twice as fast: the halved capacitor. That is the structure solved here, one node per
// capacitor, each branch between two nodes a diode pair: current tanh (xi d) / xi for a difference d, as the differential
// equations of a diode ladder have it. Zero-delay form, trapezoidal integrators, the branches' conductances taken from
// the last solution (one linear solve per sample, Mystran's cheap method), bounded at any cutoff.
//
// Against Potion's "Diode 24" (filters/... in Potion's Filter.h): that one is a four-stage ladder with half-strength
// coupling, equal stages, a single one-pole high-pass and a resonance normalised so that it stays musical in a synth
// voice. This one has the published polynomial and poles (half first capacitor), the published loop threshold, all the
// published coupling poles in their places, and a diode pair in every branch; it is meant to do this one job.
//
// setFeedback's K is Stinchcombe's 18.7 k. What the top of the knob should be is the voice's choice (AcidVoice.h).

#include "../core/IdleGate.h"
#include "../core/Inline.h"
#include "../oversampling/IirHalfBand.h"
#include <cmath>
#include <bidoo/dsp/core/SampleRate.h>
#include <bidoo/dsp/core/IsFinite.h>

namespace bidoo::dsp
{
// The core: one step at the rate it is prepared at. It is a kernel for oversampled callers (DiodeLadder8x below,
// AcidVoice): never on host-rate audio, where its diodes' products fold back.
class DiodeLadder
{
public:
    // The core's loop oscillates at this gain (ideal core: |D (j w)| where its phase is 180 degrees).
    static constexpr double kOscillationGain = 17.0;
    // Stinchcombe's factor on k.
    static constexpr double kPublishedGain = 18.7;
    // The resonance peak of the core sits at this factor of the ladder's wa (and 2^(1/4) of Stinchcombe's wc).
    static constexpr double kSqrt2 = 1.41421356237309504880;
    static constexpr double kWcToPeak = 1.18920711500272106672;

    void prepare (double sampleRate) noexcept
    {
        design (safeSampleRate (sampleRate)); // a NaN, an infinite, a zero or a negative rate reads as 48 kHz (F-1096)
        reset();
    }

    // The rate changes while the ladder plays (an oversampling factor switched, F-1502): the sections are designed at
    // the new rate and every state carries over as the same analog state, the capacitors' voltages and the currents
    // through them, so the ladder plays on as one that had run at the new rate. From the next process () on, g is the
    // new rate's (gainForResonance at that rate). The same rate changes nothing. Control rate: it has a tan in it.
    void setRate (double sampleRate) noexcept
    {
        sampleRate = safeSampleRate (sampleRate);
        if (sampleRate == fs)
            return;
        // Each first-order section: its last input and output (io[k], io[k + 1]), from its state at the old
        // coefficients (z = b1 x - a1 y); the new section takes the state it would have after that same step.
        double preIo[3], fbIo[7], postIo[4];
        auto trace = [] (const Section* q, int n, double x, double* io)
        {
            io[0] = x;
            for (int k = 0; k < n; ++k)
                io[k + 1] = x = std::abs (q[k].a1) > 1.0e-9 ? (q[k].b1 * x - q[k].z) / q[k].a1 : x;
        };
        trace (pre, 2, xLast, preIo);
        trace (fb, 6, v[3], fbIo);
        trace (post, 3, 1.06 * v[3], postIo);

        // the ladder: its state is s = v + g I, the node's voltage and the step's current through it; the currents
        // stay, g becomes the new rate's for the same cutoff (the bilinear warp of gainForResonance)
        const double ratio = gainRatio (gLast, sampleRate / fs);
        for (int i = 0; i < 4; ++i)
            s[i] = v[i] + (s[i] - v[i]) * ratio;
        gLast *= ratio; // the new rate's g: a second setRate before any process () starts from it

        design (sampleRate);
        auto carry = [] (Section* q, int n, const double* io)
        {
            for (int k = 0; k < n; ++k)
                q[k].z = q[k].b1 * io[k] - q[k].a1 * io[k + 1];
        };
        carry (pre, 2, preIo);
        carry (fb, 6, fbIo);
        carry (post, 3, postIo);
    }

    void reset() noexcept
    {
        for (int i = 0; i < 4; ++i)
            s[i] = v[i] = 0.0;
        uLast = xLast = gLast = 0.0;
        for (auto& q : pre)
            q.z = 0.0;
        for (auto& q : post)
            q.z = 0.0;
        for (auto& q : fb)
            q.z = 0.0;
    }

    // xi: how fast the diodes bend (1 / level of the tanh's knee, in the input's units); 0 is linear. asym: an offset in
    // the first branch's operating point (its transistors are not matched like a diode pair): even harmonics, and the
    // loop's asymmetry at high resonance.
    void setNonlinearity (double xi, double asym) noexcept
    {
        bend = xi;
        offset = asym;
    }

    // The integrators' gain that puts the resonance peak on hz, exactly at any rate (the bilinear warp applied at the
    // peak). Control rate: it has a tan in it.
    static double gainForResonance (double hz, double sampleRate) noexcept
    {
        return std::tan (3.14159265358979323846 * hz / sampleRate) / kSqrt2;
    }

    // One sample. g from gainForResonance (glide it across a control block), K the resonance loop's gain.
    BIDOO_DSP_INLINE double process (double x, double g, double K) noexcept
    {
        xLast = x;
        gLast = g;
        // the branches' conductances from the last solution, times the integrators' gain; the last branch counts
        // twice (the small capacitor)
        const double g1 = g * conductance (bend * (uLast - v[0]) + offset);
        const double g2 = g * conductance (bend * (v[0] - v[1]));
        const double g3 = g * conductance (bend * (v[1] - v[2]));
        const double g4 = g * conductance (bend * (v[2] - v[3]));
        const double a4 = 2.0 * g4;

        // The nodes: M v = (g1 u + s0, s1, s2, s3), M tridiagonal with 1 + g1 + g2, 1 + g2 + g3, 1 + g3 + g4, 1 + a4
        // on the diagonal, -g2, -g3, -g4 above it and -g2, -g3, -a4 under it. Every minor of M is a sum of positive
        // products, so the solution comes in closed form with nothing cancelling, det v_i = A_i u + B_i, and the loop
        // waits for one division (two, side by side) where the elimination node by node waited for five in a row
        // (F-1502).
        const double m0 = 1.0 + g1 + g2;
        const double M01 = (1.0 + g1) * (1.0 + g2) + g2; // minors from the first node
        const double N01 = M01 + g3 * m0;
        const double gM = g3 * M01;
        const double T = N01 * (1.0 + g4) + gM;
        const double q4 = 1.0 + a4; // and from the last
        const double R3 = q4 + g4;
        const double Q3 = (1.0 + g3) * q4 + g4;
        const double Q2 = (1.0 + g2) * Q3 + g3 * R3;
        const double det = N01 * R3 + q4 * gM;
        const double P3 = q4 * s[2] + g4 * s[3];
        const double h = g2 * s[0] + m0 * s[1];
        const double g12 = g1 * g2, g123 = g12 * g3;
        const double G = g123 * a4; // the output's gain from u
        const double D = a4 * (g3 * h + N01 * s[2]) + T * s[3];

        // what the feedback chain says with no new input, after each of its sections: f = fbGain y + fs0
        double fq[6];
        double fs0 = 0.0;
        for (int k = 0; k < 6; ++k)
            fq[k] = fs0 = fb[k].b0 * fs0 + fb[k].z;

        // y = (G u + D) / det, u = xIn - K (fbGain y + fs0): the delay-free loop
        double xIn = x;
        for (auto& q : pre)
            xIn = q.step (xIn);
        const double X = xIn - K * fs0, Kfb = K * fbGain;
        const double invLoop = 1.0 / (det + Kfb * G), invDet = 1.0 / det;
        const double y = (G * X + D) * invLoop;
        const double u = (X * det - Kfb * D) * invLoop;

        v[0] = (g1 * Q2 * invDet) * u + (Q2 * s[0] + g2 * (Q3 * s[1] + g3 * P3)) * invDet;
        v[1] = (g12 * Q3 * invDet) * u + (Q3 * h + g3 * m0 * P3) * invDet;
        v[2] = (g123 * q4 * invDet) * u + (g3 * q4 * h + N01 * P3) * invDet;
        v[3] = y;
        for (int i = 0; i < 4; ++i)
            s[i] = 2.0 * v[i] - s[i];
        uLast = u;

        // the feedback chain takes y: section k's input is fbP[k-1] y + fq[k-1], its state z' = e x - a1 z
        fb[0].z = fbE[0] * y - fb[0].a1 * fb[0].z;
        for (int k = 1; k < 6; ++k)
            fb[k].z = fbE[k] * (fbP[k - 1] * y + fq[k - 1]) - fb[k].a1 * fb[k].z;

        double out = 1.06 * y;
        for (auto& q : post)
            out = q.step (out);
        // A NaN or an infinity (in the input, or in g / K) would stay in every node: the ladder goes
        // back to silence by itself and plays on from there, as a reset one. Every state feeds the
        // output, so checking it is enough; finite audio is untouched.
        if (! isFiniteFast (out))
            return resetToSilence();
        return out;
    }

    // tanh (x) / x; 7/6 Pade (as shaping/TanhPade.h) with the x's taken out, 1 / |x| past where it meets 1. No branch
    // (a driven ladder crosses the knee at random) and the polynomials in two halves (Estrin): it is on the loop's path.
    static BIDOO_DSP_INLINE double conductance (double x) noexcept
    {
        const double x2 = x * x, x4 = x2 * x2;
        const double num = (135135.0 + 17325.0 * x2) + x4 * (378.0 + x2);
        const double den = (135135.0 + 62370.0 * x2) + x4 * (3150.0 + 28.0 * x2);
        const bool past = x2 >= 24.7;
        return (past ? 1.0 : num) / (past ? std::abs (x) : den);
    }

    // Always true since process() recovers by itself; kept for the callers that still check.
    bool isFinite() const noexcept { return isFiniteFast (v[3]) && isFiniteFast (s[0]) && isFiniteFast (post[2].z); }

private:
    BIDOO_DSP_NOINLINE double resetToSilence() noexcept
    {
        reset();
        return 0.0;
    }

    // first order, y = b0 x + z, z' = b1 x - a1 y; double, the corners are thousands of times below the rate
    struct Section
    {
        double b0 = 1.0, b1 = 0.0, a1 = 0.0, z = 0.0;
        BIDOO_DSP_INLINE double step (double x) noexcept
        {
            const double y = b0 * x + z;
            z = b1 * x - a1 * y;
            return y;
        }
    };

    void design (double sampleRate) noexcept
    {
        fs = sampleRate;
        const double c = 2.0 * sampleRate;
        auto set = [c] (Section& q, double zero, double pole)
        {
            q.b0 = (c + zero) / (c + pole);
            q.b1 = (zero - c) / (c + pole);
            q.a1 = (pole - c) / (c + pole);
        };
        set (pre[0], 109.9, 578.1);
        set (pre[1], 34.0, 97.5);
        set (post[0], 0.0, 38.5);
        set (post[1], 0.0, 20.0);
        set (post[2], 0.0, 4.45);
        static constexpr double fbZero[6] = { 0.0, 4.40, 0.0, 0.0, 46.5, 0.0 };
        static constexpr double fbPole[6] = { 4.45, 7.41, 20.0, 38.5, 97.5, 578.1 };
        fbGain = 1.0;
        for (int k = 0; k < 6; ++k)
        {
            set (fb[k], fbZero[k], fbPole[k]);
            fbGain *= fb[k].b0;
            fbP[k] = fbGain;
            // b1 - a1 b0 without its cancellation: the state's gain from the section's input
            fbE[k] = 2.0 * c * (fbZero[k] - fbPole[k]) / ((c + fbPole[k]) * (c + fbPole[k]));
        }
    }

    // g at a rate `times` the present one over g here, for the same cutoff
    static double gainRatio (double g, double times) noexcept
    {
        if (! (g > 0.0 && g < 1.0e6))
            return 1.0 / times;
        const double t = kSqrt2 * g;
        return std::tan (std::fmin (std::atan (t) / times, 1.5)) / t;
    }

    double fs = 48000.0;
    double s[4] = {}, v[4] = {};
    double uLast = 0.0, xLast = 0.0, gLast = 0.0;
    double bend = 1.0, offset = 0.0, fbGain = 1.0;
    Section pre[2], post[3], fb[6];
    double fbP[6] = {}, fbE[6] = {}; // the chain's gain up to each section, each section's e
};
// The ladder at the host's rate, its core at 8 x (384 kHz from 48 kHz). The diodes turn whatever reaches them into
// harmonics of every order: at 1 x, driven (K 3, bend 8, asymmetry 0.3) they fold back to +11 dB against its own output
// on tones of 12 to 20 kHz (the bare core's contract measure, F-1089), still -1 dB at 4 x (the 8th harmonic of a 12 kHz
// tone lands near 400 Hz, under the driven low-pass); at 8 x under -60 dB. Use this one wherever the ladder takes audio
// at the host's rate; AcidVoice runs the core inside its own chain (oscillator and ladder oversampled together). The
// half-bands: <8, 40> between 1 x and 2 x, <4, 250> between 2 x and 4 x and between 4 x and 8 x.
// Cost: eight core steps and six half-band passes per sample. g from gainForResonance below (at the core's rate).
class DiodeLadder8x
{
public:
    static constexpr int kFactor = 8;

    void prepare (double sampleRate) noexcept
    {
        ladder.prepare (sampleRate * kFactor);
        // idle path (F-1277): the slowest state is the coupling capacitors' pole at 4.45 rad/s (0.22 s), 20 time constants;
        // the ladder's own poles and its loop (K under 17) ring out in milliseconds; from K 17 up the loop sings and holds,
        // so it never rests (idleTailSamples (K), F-1794: it was cut after 4.5 s of silence, then restarted with a click)
        idleTail = (std::int64_t) (4.5 * sampleRate);
        reset();
    }
    void reset() noexcept
    {
        idle.reset();
        ladder.reset();
        up2 = {};
        down2 = {};
        up4 = {};
        down4 = {};
        up8 = {};
        down8 = {};
    }
    void setNonlinearity (double xi, double asym) noexcept { ladder.setNonlinearity (xi, asym); }
    // The integrators' gain at the core's rate for a peak on hz, sampleRate being the host's.
    static double gainForResonance (double hz, double sampleRate) noexcept
    {
        return DiodeLadder::gainForResonance (hz, sampleRate * kFactor);
    }

    BIDOO_DSP_INLINE float process (float x, double g, double K) noexcept
    {
        float a[2], b[4], u[8];
        up2.up (C8::c, x, a[0], a[1]);
        for (int i = 0; i < 2; ++i)
            up4.up (C4::c, a[i], b[2 * i], b[2 * i + 1]);
        for (int i = 0; i < 4; ++i)
            up8.up (C4::c, b[i], u[2 * i], u[2 * i + 1]);
        for (float& w : u)
            w = (float) ladder.process (w, g, K);
        for (int i = 0; i < 4; ++i)
            b[i] = down8.down (C4::c, u[2 * i], u[2 * i + 1]);
        for (int i = 0; i < 2; ++i)
            a[i] = down4.down (C4::c, b[2 * i], b[2 * i + 1]);
        return down2.down (C8::c, a[0], a[1]);
    }

    // A block of host samples, `in` and `out` may be the same. Exact zeros in a ladder that has rested (reset, or
    // after idleTail samples of silent input) give zeros and no work (F-1277: 8 core steps and 6 half-band passes a
    // sample otherwise); any other block is process() sample by sample, bit for bit. Do not mix with process() on one
    // instance: the gate only sees the blocks.
    void processBlock (const float* in, float* out, int n, double g, double K) noexcept
    {
        if (idle.skip (in, nullptr, n, idleTailSamples (K)))
        {
            for (int i = 0; i < n; ++i)
                out[i] = 0.0f;
            return;
        }
        for (int i = 0; i < n; ++i)
            out[i] = process (in[i], g, K);
    }

    bool idleAsleep() const noexcept { return idle.asleep(); }
    // The silence after which a ladder played at K rests: never from the oscillation gain up (the loop sings on its own).
    std::int64_t idleTailSamples (double K) const noexcept
    {
        return K >= DiodeLadder::kOscillationGain ? IdleGate::kNever : idleTail;
    }
    bool isFinite() const noexcept { return ladder.isFinite(); }

private:
    IdleGate idle;
    std::int64_t idleTail = 0;
    using C8 = IirHalfBandCoefs<8, 40>;
    using C4 = IirHalfBandCoefs<4, 250>;
    DiodeLadder ladder;
    IirHalfBand<8> up2, down2;
    IirHalfBand<4> up4, down4, up8, down8; // each stage one stream at its rate, in time order
};
} // namespace bidoo::dsp
