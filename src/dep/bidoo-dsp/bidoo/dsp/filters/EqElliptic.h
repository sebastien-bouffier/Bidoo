#pragma once

// Elliptic (Cauer) low-pass prototypes, passband edge at 1 rad/s, as second-order sections (zero
// frequency, pole frequency and pole Q). Used by the EQ designs (filters/EqAnalog.h) for brickwall
// cuts: flat to the cutoff, then a stop band reached in a fraction of an octave.
//
// Method: Orfanidis, "Lecture Notes on Elliptic Filter Design" (Landen transformations for the
// Jacobi elliptic functions cd, sn and their inverses, and the degree equation). From Egau.

#include "../core/Math.h"
#include <algorithm>
#include <cmath>
#include <complex>

namespace bidoo::dsp::eq::elliptic
{
using cplx = std::complex<double>;
constexpr int kLanden = 8;     // Landen steps: far below double precision after 8
constexpr int kMaxPairs = 16;  // second-order sections a prototype can hold (order 32)

inline void landen (double k, double* v)
{
    for (int n = 0; n < kLanden; ++n)
    {
        k = k / (1.0 + std::sqrt (1.0 - k * k));
        k *= k;
        v[n] = k;
    }
}

// cd (u K, k)
inline cplx cde (cplx u, double k)
{
    double v[kLanden];
    landen (k, v);
    cplx w = std::cos (u * (kPi / 2.0));
    for (int n = kLanden - 1; n >= 0; --n)
        w = (1.0 + v[n]) * w / (1.0 + v[n] * w * w);
    return w;
}

// sn (u K, k)
inline cplx sne (cplx u, double k)
{
    double v[kLanden];
    landen (k, v);
    cplx w = std::sin (u * (kPi / 2.0));
    for (int n = kLanden - 1; n >= 0; --n)
        w = (1.0 + v[n]) * w / (1.0 + v[n] * w * w);
    return w;
}

// The inverse of cde, in units of K.
inline cplx acde (cplx w, double k)
{
    double v[kLanden];
    landen (k, v);
    for (int n = 0; n < kLanden; ++n)
    {
        const double v1 = n == 0 ? k : v[n - 1];
        w = w / (1.0 + std::sqrt (1.0 - w * w * (v1 * v1))) * (2.0 / (1.0 + v[n]));
    }
    return std::acos (w) * (2.0 / kPi);
}

inline cplx asne (cplx w, double k) { return 1.0 - acde (w, k); }

// Second-order sections of an even-order elliptic low pass:
//   H(s) = gain * prod (s^2 + zero^2) / (s^2 + (pole / q) s + pole^2) * (pole^2 / zero^2)
// (each section unity at DC, the whole starting at the ripple's floor).
struct Prototype
{
    int pairs = 0;
    double zero[kMaxPairs] {}, pole[kMaxPairs] {}, q[kMaxPairs] {}, gain = 1.0;
};

// order: even, 2..32; rippleDb: passband ripple; stopDb: stop band attenuation.
inline Prototype design (int order, double rippleDb, double stopDb)
{
    Prototype pr;
    const int L = order / 2;
    const double ep = std::sqrt (std::pow (10.0, rippleDb / 10.0) - 1.0);
    const double es = std::sqrt (std::pow (10.0, stopDb / 10.0) - 1.0);
    const double k1 = ep / es, kc1 = std::sqrt (1.0 - k1 * k1);
    // degree equation: the selectivity k for this order
    double prod = 1.0;
    for (int i = 1; i <= L; ++i)
        prod *= sne ((2.0 * i - 1.0) / order, kc1).real();
    const double kp = std::pow (kc1, (double) order) * std::pow (prod, 4.0);
    const double k = std::sqrt (1.0 - kp * kp);
    const cplx v0 = cplx (0.0, -1.0) * asne (cplx (0.0, 1.0 / ep), k1) / (double) order;
    pr.pairs = std::min (L, kMaxPairs);
    for (int i = 0; i < pr.pairs; ++i)
    {
        const double ui = (2.0 * (i + 1) - 1.0) / order;
        pr.zero[i] = 1.0 / (k * cde (ui, k).real());
        const cplx p = cplx (0.0, 1.0) * cde (cplx (ui, 0.0) - cplx (0.0, 1.0) * v0, k);
        const double wp = std::abs (p);
        pr.pole[i] = wp;
        pr.q[i] = wp / (-2.0 * p.real());
    }
    pr.gain = std::pow (10.0, -rippleDb / 20.0); // even order: the passband starts at the ripple's floor
    return pr;
}

// The brickwall of the EQ cuts: order 12, 0.05 dB ripple, 100 dB stop band (reached about a
// quarter octave past the edge). Designed once, at program start: a function-local static would
// take a lock the first time each thread asks (the audio thread, designing a band).
inline const Prototype kBrickwall = design (12, 0.05, 100.0);

inline const Prototype& brickwall() { return kBrickwall; }
} // namespace bidoo::dsp::eq::elliptic
