#pragma once

// Simd.h: the one portable SIMD layer of bidoo-dsp (DSP-TOOLCHAIN-PLAN.md section 5).
//
// vec<float, 4> is four float lanes, mask<float, 4> four wide lane masks (all bits set or clear, SSE /
// NEON style). vec<double, 2> (double2, 2026-11-28, Patriarch's POLY ladders: lanes = voices) is two double
// lanes with the arithmetic, comparisons, select, load and store only. The names follow C++26 std::simd (vec, mask, select, reduce, unchecked_load,
// unchecked_store, min, max, abs, floor, sqrt, comparisons), so moving to std::simd later is a rename.
//
// Backends, chosen once here (each in an inline namespace of its own, so two translation units built
// with different backends never clash):
//  - GCC / clang vector extensions (GCC, clang, clang-cl, Apple Clang; x86 and ARM alike): the default;
//  - SSE intrinsics for MSVC alone (it has no vector extensions);
//  - scalar (four floats), for tests and other targets; force it with BIDOO_DSP_SIMD_SCALAR.
//
// Target specifics (floor on SSE2 against SSE4.1, NEON) are tag overloads chosen by best_tag, never
// #ifdef inside an operation. Width 4 is the portable width; 8 lanes belong in a runtime-dispatched
// AVX2 file. Interop with VCV Rack: vec (f4.v) and rack::simd::float_4 (v.native()), both __m128 /
// float32x4_t. Arithmetic is IEEE per lane: no reassociation, so a block whose lanes are output frames
// sums in the scalar order and matches its scalar version bit for bit when FMA contraction is off.

#include <bidoo/dsp/core/Inline.h>

#include <cmath>
#include <cstdint>
#include <cstring>

#if defined(BIDOO_DSP_SIMD_SCALAR)
 #define BIDOO_DSP_SIMD_BACKEND_SCALAR 1
#elif defined(__GNUC__) || defined(__clang__)
 #define BIDOO_DSP_SIMD_BACKEND_VECEXT 1
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
 #define BIDOO_DSP_SIMD_BACKEND_MSVC_SSE 1
#else
 #define BIDOO_DSP_SIMD_BACKEND_SCALAR 1
#endif

#if ! defined(BIDOO_DSP_SIMD_BACKEND_SCALAR)
 #if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
  #define BIDOO_DSP_SIMD_X86 1
  #include <emmintrin.h>
  // MSVC's /arch:SSE4.2 defines no macro (VS 18, 2026-11-24): an MSVC build at x86-64-v2 also
  // defines BIDOO_DSP_SIMD_ASSUME_SSE41
  #if defined(__SSE4_1__) || defined(__AVX__) || defined(BIDOO_DSP_SIMD_ASSUME_SSE41)
   #include <smmintrin.h>
   #define BIDOO_DSP_SIMD_SSE41 1
  #endif
 #elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
  #define BIDOO_DSP_SIMD_NEON 1
  #include <arm_neon.h>
 #endif
#endif

namespace bidoo::dsp::simd
{
// Target tags, most general first. best_tag is the best this translation unit was compiled for.
struct generic_tag {};
struct sse2_tag : generic_tag {};
struct sse41_tag : sse2_tag {};
struct avx2_tag : sse41_tag {};
struct neon_tag : generic_tag {};

#if defined(BIDOO_DSP_SIMD_SSE41)
using best_tag = sse41_tag;
#elif defined(BIDOO_DSP_SIMD_X86)
using best_tag = sse2_tag;
#elif defined(BIDOO_DSP_SIMD_NEON)
using best_tag = neon_tag;
#else
using best_tag = generic_tag;
#endif

// everything below lives in an inline namespace named after the backend
#if defined(BIDOO_DSP_SIMD_BACKEND_VECEXT)
inline namespace vecext
#elif defined(BIDOO_DSP_SIMD_BACKEND_MSVC_SSE)
inline namespace msvc_sse
#else
inline namespace scalar
#endif
{
template <class T, int N>
class vec;
template <class T, int N>
class mask;

#if defined(BIDOO_DSP_SIMD_BACKEND_VECEXT)
#if defined(BIDOO_DSP_SIMD_X86)
typedef __m128 f32x4; // __m128 is a vector-extension type on GCC / clang: one type, no conversion
#else
typedef float f32x4 __attribute__ ((vector_size (16)));
#endif
typedef std::int32_t i32x4 __attribute__ ((vector_size (16)));

template <>
class mask<float, 4>
{
public:
    mask() = default;
    explicit mask (bool b) : m (i32x4 {} - (std::int32_t) b) {}
    explicit mask (i32x4 bits) : m (bits) {}
    bool operator[] (int i) const { return m[i] != 0; }
    friend mask operator&& (mask a, mask b) { return mask (a.m & b.m); }
    friend mask operator|| (mask a, mask b) { return mask (a.m | b.m); }
    friend mask operator! (mask a) { return mask (~a.m); }
    i32x4 m {};
};

template <>
class vec<float, 4>
{
public:
    using value_type = float;
    using mask_type = mask<float, 4>;
    static constexpr int size() { return 4; }
 #if defined(BIDOO_DSP_SIMD_NEON)
    using native_type = float32x4_t;
 #else
    using native_type = f32x4;
 #endif

    vec() = default;
    BIDOO_DSP_INLINE vec (float x) : v (f32x4 {} + x) {}
    BIDOO_DSP_INLINE explicit vec (f32x4 x) : v (x) {}
 #if defined(BIDOO_DSP_SIMD_NEON)
    BIDOO_DSP_INLINE explicit vec (native_type x) { std::memcpy (&v, &x, 16); }
    BIDOO_DSP_INLINE native_type native() const
    {
        native_type x;
        std::memcpy (&x, &v, 16);
        return x;
    }
 #else
    BIDOO_DSP_INLINE native_type native() const { return v; }
 #endif
    BIDOO_DSP_INLINE float operator[] (int i) const { return v[i]; }

    BIDOO_DSP_INLINE friend vec operator+ (vec a, vec b) { return vec (a.v + b.v); }
    BIDOO_DSP_INLINE friend vec operator- (vec a, vec b) { return vec (a.v - b.v); }
    BIDOO_DSP_INLINE friend vec operator* (vec a, vec b) { return vec (a.v * b.v); }
    BIDOO_DSP_INLINE friend vec operator/ (vec a, vec b) { return vec (a.v / b.v); }
    BIDOO_DSP_INLINE friend vec operator- (vec a) { return vec (-a.v); }
    BIDOO_DSP_INLINE friend mask_type operator== (vec a, vec b) { return mask_type ((i32x4) (a.v == b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator!= (vec a, vec b) { return mask_type ((i32x4) (a.v != b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator< (vec a, vec b) { return mask_type ((i32x4) (a.v < b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator<= (vec a, vec b) { return mask_type ((i32x4) (a.v <= b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator> (vec a, vec b) { return mask_type ((i32x4) (a.v > b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator>= (vec a, vec b) { return mask_type ((i32x4) (a.v >= b.v)); }

    f32x4 v {};
};

using float4 = vec<float, 4>;

BIDOO_DSP_INLINE float4 select (mask<float, 4> k, float4 a, float4 b)
{
    return float4 (k.m != 0 ? a.v : b.v);
}

BIDOO_DSP_INLINE float4 unchecked_load_f4 (const float* p)
{
    f32x4 x;
    std::memcpy (&x, p, 16);
    return float4 (x);
}

BIDOO_DSP_INLINE void unchecked_store (float4 a, float* p) { std::memcpy (p, &a.v, 16); }

BIDOO_DSP_INLINE float4 abs (float4 a)
{
    const i32x4 bits = (i32x4) a.v & 0x7fffffff;
    return float4 ((f32x4) bits);
}

namespace detail
{
// generic floor: truncate through int32 and step down where truncation went up; lanes of 2^23 and
// more (inf, NaN too) are already whole and kept, and x's sign goes back on (floor (-0) is -0)
BIDOO_DSP_INLINE float4 floor (float4 a, generic_tag)
{
    const f32x4 t = __builtin_convertvector (__builtin_convertvector (a.v, i32x4), f32x4);
    const f32x4 f = t - (f32x4) ((i32x4) (t > a.v) & (i32x4) (f32x4 {} + 1.0f));
    const i32x4 big = (i32x4) abs (a).v >= (i32x4) (f32x4 {} + 8388608.0f); // integer compare: NaN is big too
    const f32x4 signed_ = (f32x4) ((i32x4) f | ((i32x4) a.v & (std::int32_t) 0x80000000)); // floor (-0) = -0
    return float4 (big != 0 ? a.v : signed_);
}
} // namespace detail

#if defined(BIDOO_DSP_SIMD_X86)
typedef __m128d f64x2;
#else
typedef double f64x2 __attribute__ ((vector_size (16)));
#endif
typedef std::int64_t i64x2 __attribute__ ((vector_size (16)));

template <>
class mask<double, 2>
{
public:
    mask() = default;
    explicit mask (bool b) : m (i64x2 {} - (std::int64_t) b) {}
    explicit mask (i64x2 bits) : m (bits) {}
    bool operator[] (int i) const { return m[i] != 0; }
    friend mask operator&& (mask a, mask b) { return mask (a.m & b.m); }
    friend mask operator|| (mask a, mask b) { return mask (a.m | b.m); }
    friend mask operator! (mask a) { return mask (~a.m); }
    i64x2 m {};
};

template <>
class vec<double, 2>
{
public:
    using value_type = double;
    using mask_type = mask<double, 2>;
    static constexpr int size() { return 2; }

    vec() = default;
    BIDOO_DSP_INLINE vec (double x) : v (f64x2 {} + x) {}
    BIDOO_DSP_INLINE explicit vec (f64x2 x) : v (x) {}
    BIDOO_DSP_INLINE static vec of2 (double x, double y) { return vec (f64x2 { x, y }); }   // lanes x, y
    BIDOO_DSP_INLINE double operator[] (int i) const { return v[i]; }

    BIDOO_DSP_INLINE friend vec operator+ (vec a, vec b) { return vec (a.v + b.v); }
    BIDOO_DSP_INLINE friend vec operator- (vec a, vec b) { return vec (a.v - b.v); }
    BIDOO_DSP_INLINE friend vec operator* (vec a, vec b) { return vec (a.v * b.v); }
    BIDOO_DSP_INLINE friend vec operator/ (vec a, vec b) { return vec (a.v / b.v); }
    BIDOO_DSP_INLINE friend vec operator- (vec a) { return vec (-a.v); }
    BIDOO_DSP_INLINE friend mask_type operator< (vec a, vec b) { return mask_type ((i64x2) (a.v < b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator<= (vec a, vec b) { return mask_type ((i64x2) (a.v <= b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator> (vec a, vec b) { return mask_type ((i64x2) (a.v > b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator>= (vec a, vec b) { return mask_type ((i64x2) (a.v >= b.v)); }

    f64x2 v {};
};

using double2 = vec<double, 2>;

BIDOO_DSP_INLINE double2 select (mask<double, 2> k, double2 a, double2 b) { return double2 (k.m != 0 ? a.v : b.v); }

BIDOO_DSP_INLINE double2 unchecked_load_d2 (const double* p)
{
    f64x2 x;
    std::memcpy (&x, p, 16);
    return double2 (x);
}

BIDOO_DSP_INLINE void unchecked_store (double2 a, double* p) { std::memcpy (p, &a.v, 16); }

#elif defined(BIDOO_DSP_SIMD_BACKEND_MSVC_SSE)
template <>
class mask<float, 4>
{
public:
    mask() = default;
    explicit mask (bool b) : m (_mm_castsi128_ps (_mm_set1_epi32 (b ? -1 : 0))) {}
    explicit mask (__m128 bits) : m (bits) {}
    bool operator[] (int i) const { return ((_mm_movemask_ps (m) >> i) & 1) != 0; }
    friend mask operator&& (mask a, mask b) { return mask (_mm_and_ps (a.m, b.m)); }
    friend mask operator|| (mask a, mask b) { return mask (_mm_or_ps (a.m, b.m)); }
    friend mask operator! (mask a) { return mask (_mm_xor_ps (a.m, _mm_castsi128_ps (_mm_set1_epi32 (-1)))); }
    __m128 m = _mm_setzero_ps();
};

template <>
class vec<float, 4>
{
public:
    using value_type = float;
    using mask_type = mask<float, 4>;
    using native_type = __m128;
    static constexpr int size() { return 4; }

    vec() = default;
    BIDOO_DSP_INLINE vec (float x) : v (_mm_set1_ps (x)) {}
    BIDOO_DSP_INLINE explicit vec (__m128 x) : v (x) {}
    BIDOO_DSP_INLINE native_type native() const { return v; }
    BIDOO_DSP_INLINE float operator[] (int i) const
    {
        alignas (16) float t[4];
        _mm_store_ps (t, v);
        return t[i];
    }

    BIDOO_DSP_INLINE friend vec operator+ (vec a, vec b) { return vec (_mm_add_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator- (vec a, vec b) { return vec (_mm_sub_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator* (vec a, vec b) { return vec (_mm_mul_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator/ (vec a, vec b) { return vec (_mm_div_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator- (vec a) { return vec (_mm_xor_ps (a.v, _mm_set1_ps (-0.0f))); }
    BIDOO_DSP_INLINE friend mask_type operator== (vec a, vec b) { return mask_type (_mm_cmpeq_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator!= (vec a, vec b) { return mask_type (_mm_cmpneq_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator< (vec a, vec b) { return mask_type (_mm_cmplt_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator<= (vec a, vec b) { return mask_type (_mm_cmple_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator> (vec a, vec b) { return mask_type (_mm_cmpgt_ps (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator>= (vec a, vec b) { return mask_type (_mm_cmpge_ps (a.v, b.v)); }

    __m128 v = _mm_setzero_ps();
};

using float4 = vec<float, 4>;

BIDOO_DSP_INLINE float4 select (mask<float, 4> k, float4 a, float4 b)
{
    return float4 (_mm_or_ps (_mm_and_ps (k.m, a.v), _mm_andnot_ps (k.m, b.v)));
}

BIDOO_DSP_INLINE float4 unchecked_load_f4 (const float* p) { return float4 (_mm_loadu_ps (p)); }
BIDOO_DSP_INLINE void unchecked_store (float4 a, float* p) { _mm_storeu_ps (p, a.v); }
BIDOO_DSP_INLINE float4 abs (float4 a) { return float4 (_mm_andnot_ps (_mm_set1_ps (-0.0f), a.v)); }

namespace detail
{
BIDOO_DSP_INLINE float4 floor (float4 a, generic_tag)
{
    alignas (16) float t[4];
    _mm_store_ps (t, a.v);
    for (auto& x : t)
        x = std::floor (x);
    return float4 (_mm_load_ps (t));
}
} // namespace detail

template <>
class mask<double, 2>
{
public:
    mask() = default;
    explicit mask (bool b) : m (_mm_castsi128_pd (_mm_set1_epi32 (b ? -1 : 0))) {}
    explicit mask (__m128d bits) : m (bits) {}
    bool operator[] (int i) const { return ((_mm_movemask_pd (m) >> i) & 1) != 0; }
    friend mask operator&& (mask a, mask b) { return mask (_mm_and_pd (a.m, b.m)); }
    friend mask operator|| (mask a, mask b) { return mask (_mm_or_pd (a.m, b.m)); }
    friend mask operator! (mask a) { return mask (_mm_xor_pd (a.m, _mm_castsi128_pd (_mm_set1_epi32 (-1)))); }
    __m128d m = _mm_setzero_pd();
};

template <>
class vec<double, 2>
{
public:
    using value_type = double;
    using mask_type = mask<double, 2>;
    static constexpr int size() { return 2; }

    vec() = default;
    BIDOO_DSP_INLINE vec (double x) : v (_mm_set1_pd (x)) {}
    BIDOO_DSP_INLINE explicit vec (__m128d x) : v (x) {}
    BIDOO_DSP_INLINE static vec of2 (double x, double y) { return vec (_mm_set_pd (y, x)); }   // lanes x, y
    BIDOO_DSP_INLINE double operator[] (int i) const
    {
        alignas (16) double t[2];
        _mm_store_pd (t, v);
        return t[i];
    }

    BIDOO_DSP_INLINE friend vec operator+ (vec a, vec b) { return vec (_mm_add_pd (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator- (vec a, vec b) { return vec (_mm_sub_pd (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator* (vec a, vec b) { return vec (_mm_mul_pd (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator/ (vec a, vec b) { return vec (_mm_div_pd (a.v, b.v)); }
    BIDOO_DSP_INLINE friend vec operator- (vec a) { return vec (_mm_xor_pd (a.v, _mm_set1_pd (-0.0))); }
    BIDOO_DSP_INLINE friend mask_type operator< (vec a, vec b) { return mask_type (_mm_cmplt_pd (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator<= (vec a, vec b) { return mask_type (_mm_cmple_pd (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator> (vec a, vec b) { return mask_type (_mm_cmpgt_pd (a.v, b.v)); }
    BIDOO_DSP_INLINE friend mask_type operator>= (vec a, vec b) { return mask_type (_mm_cmpge_pd (a.v, b.v)); }

    __m128d v = _mm_setzero_pd();
};

using double2 = vec<double, 2>;

BIDOO_DSP_INLINE double2 select (mask<double, 2> k, double2 a, double2 b)
{
    return double2 (_mm_or_pd (_mm_and_pd (k.m, a.v), _mm_andnot_pd (k.m, b.v)));
}

BIDOO_DSP_INLINE double2 unchecked_load_d2 (const double* p) { return double2 (_mm_loadu_pd (p)); }
BIDOO_DSP_INLINE void unchecked_store (double2 a, double* p) { _mm_storeu_pd (p, a.v); }

#else
template <>
class mask<float, 4>
{
public:
    mask() = default;
    explicit mask (bool b) : m { b, b, b, b } {}
    bool operator[] (int i) const { return m[i]; }
    friend mask operator&& (mask a, mask b) { return op (a, b, [] (bool x, bool y) { return x && y; }); }
    friend mask operator|| (mask a, mask b) { return op (a, b, [] (bool x, bool y) { return x || y; }); }
    friend mask operator! (mask a) { return op (a, a, [] (bool x, bool) { return ! x; }); }
    template <class F>
    static mask op (mask a, mask b, F f)
    {
        mask r;
        for (int i = 0; i < 4; ++i)
            r.m[i] = f (a.m[i], b.m[i]);
        return r;
    }
    bool m[4] {};
};

template <>
class vec<float, 4>
{
public:
    using value_type = float;
    using mask_type = mask<float, 4>;
    static constexpr int size() { return 4; }

    vec() = default;
    vec (float x) : v { x, x, x, x } {}
    float operator[] (int i) const { return v[i]; }

    template <class F>
    static vec map (vec a, vec b, F f)
    {
        vec r;
        for (int i = 0; i < 4; ++i)
            r.v[i] = f (a.v[i], b.v[i]);
        return r;
    }
    template <class F>
    static mask_type cmp (vec a, vec b, F f)
    {
        mask_type r;
        for (int i = 0; i < 4; ++i)
            r.m[i] = f (a.v[i], b.v[i]);
        return r;
    }
    friend vec operator+ (vec a, vec b) { return map (a, b, [] (float x, float y) { return x + y; }); }
    friend vec operator- (vec a, vec b) { return map (a, b, [] (float x, float y) { return x - y; }); }
    friend vec operator* (vec a, vec b) { return map (a, b, [] (float x, float y) { return x * y; }); }
    friend vec operator/ (vec a, vec b) { return map (a, b, [] (float x, float y) { return x / y; }); }
    friend vec operator- (vec a) { return map (a, a, [] (float x, float) { return -x; }); }
    friend mask_type operator== (vec a, vec b) { return cmp (a, b, [] (float x, float y) { return x == y; }); }
    friend mask_type operator!= (vec a, vec b) { return cmp (a, b, [] (float x, float y) { return x != y; }); }
    friend mask_type operator< (vec a, vec b) { return cmp (a, b, [] (float x, float y) { return x < y; }); }
    friend mask_type operator<= (vec a, vec b) { return cmp (a, b, [] (float x, float y) { return x <= y; }); }
    friend mask_type operator> (vec a, vec b) { return cmp (a, b, [] (float x, float y) { return x > y; }); }
    friend mask_type operator>= (vec a, vec b) { return cmp (a, b, [] (float x, float y) { return x >= y; }); }

    float v[4] {};
};

using float4 = vec<float, 4>;

inline float4 select (mask<float, 4> k, float4 a, float4 b)
{
    float4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = k.m[i] ? a.v[i] : b.v[i];
    return r;
}

inline float4 unchecked_load_f4 (const float* p)
{
    float4 r;
    std::memcpy (r.v, p, 16);
    return r;
}

inline void unchecked_store (float4 a, float* p) { std::memcpy (p, a.v, 16); }
inline float4 abs (float4 a) { return float4::map (a, a, [] (float x, float) { return std::fabs (x); }); }

namespace detail
{
inline float4 floor (float4 a, generic_tag) { return float4::map (a, a, [] (float x, float) { return std::floor (x); }); }
} // namespace detail

template <>
class mask<double, 2>
{
public:
    mask() = default;
    explicit mask (bool b) : m { b, b } {}
    bool operator[] (int i) const { return m[i]; }
    friend mask operator&& (mask a, mask b) { return mask2 (a.m[0] && b.m[0], a.m[1] && b.m[1]); }
    friend mask operator|| (mask a, mask b) { return mask2 (a.m[0] || b.m[0], a.m[1] || b.m[1]); }
    friend mask operator! (mask a) { return mask2 (! a.m[0], ! a.m[1]); }
    static mask mask2 (bool x, bool y)
    {
        mask r;
        r.m[0] = x;
        r.m[1] = y;
        return r;
    }
    bool m[2] {};
};

template <>
class vec<double, 2>
{
public:
    using value_type = double;
    using mask_type = mask<double, 2>;
    static constexpr int size() { return 2; }

    vec() = default;
    vec (double x) : v { x, x } {}
    double operator[] (int i) const { return v[i]; }
    static vec of2 (double x, double y)   // lanes x, y
    {
        vec r;
        r.v[0] = x;
        r.v[1] = y;
        return r;
    }
    friend vec operator+ (vec a, vec b) { return of2 (a.v[0] + b.v[0], a.v[1] + b.v[1]); }
    friend vec operator- (vec a, vec b) { return of2 (a.v[0] - b.v[0], a.v[1] - b.v[1]); }
    friend vec operator* (vec a, vec b) { return of2 (a.v[0] * b.v[0], a.v[1] * b.v[1]); }
    friend vec operator/ (vec a, vec b) { return of2 (a.v[0] / b.v[0], a.v[1] / b.v[1]); }
    friend vec operator- (vec a) { return of2 (-a.v[0], -a.v[1]); }
    friend mask_type operator< (vec a, vec b) { return mask_type::mask2 (a.v[0] < b.v[0], a.v[1] < b.v[1]); }
    friend mask_type operator<= (vec a, vec b) { return mask_type::mask2 (a.v[0] <= b.v[0], a.v[1] <= b.v[1]); }
    friend mask_type operator> (vec a, vec b) { return mask_type::mask2 (a.v[0] > b.v[0], a.v[1] > b.v[1]); }
    friend mask_type operator>= (vec a, vec b) { return mask_type::mask2 (a.v[0] >= b.v[0], a.v[1] >= b.v[1]); }

    double v[2] {};
};

using double2 = vec<double, 2>;

inline double2 select (mask<double, 2> k, double2 a, double2 b) { return double2::of2 (k.m[0] ? a.v[0] : b.v[0], k.m[1] ? a.v[1] : b.v[1]); }

inline double2 unchecked_load_d2 (const double* p) { return double2::of2 (p[0], p[1]); }
inline void unchecked_store (double2 a, double* p) { std::memcpy (p, a.v, 16); }
#endif

// ---- shared by every backend ----

BIDOO_DSP_INLINE float4& operator+= (float4& a, float4 b) { return a = a + b; }
BIDOO_DSP_INLINE float4& operator-= (float4& a, float4 b) { return a = a - b; }
BIDOO_DSP_INLINE float4& operator*= (float4& a, float4 b) { return a = a * b; }
BIDOO_DSP_INLINE float4& operator/= (float4& a, float4 b) { return a = a / b; }

// std::simd's unchecked_load<V> (first): no alignment needed, four floats (two doubles) readable from p.
template <class V>
BIDOO_DSP_INLINE V unchecked_load (const float* p)
{
    static_assert (sizeof (V) == sizeof (float4), "float loads: vec<float, 4>");
    return unchecked_load_f4 (p);
}

template <class V>
BIDOO_DSP_INLINE V unchecked_load (const double* p)
{
    static_assert (sizeof (V) == sizeof (double2), "double loads: vec<double, 2>");
    return unchecked_load_d2 (p);
}

BIDOO_DSP_INLINE double2& operator+= (double2& a, double2 b) { return a = a + b; }
BIDOO_DSP_INLINE double2& operator-= (double2& a, double2 b) { return a = a - b; }
BIDOO_DSP_INLINE double2& operator*= (double2& a, double2 b) { return a = a * b; }

// min / max as std::min / std::max: min (a, b) = b < a ? b : a, so a NaN in b gives a
BIDOO_DSP_INLINE float4 min (float4 a, float4 b) { return select (b < a, b, a); }
BIDOO_DSP_INLINE float4 max (float4 a, float4 b) { return select (a < b, b, a); }

// the sum of the four lanes, always as (v0 + v1) + (v2 + v3), so every backend gives the same bits
BIDOO_DSP_INLINE float reduce (float4 a) { return (a[0] + a[1]) + (a[2] + a[3]); }

BIDOO_DSP_INLINE bool all_of (mask<float, 4> k) { return k[0] && k[1] && k[2] && k[3]; }
BIDOO_DSP_INLINE bool any_of (mask<float, 4> k) { return k[0] || k[1] || k[2] || k[3]; }
BIDOO_DSP_INLINE bool none_of (mask<float, 4> k) { return ! any_of (k); }

namespace detail
{
#if defined(BIDOO_DSP_SIMD_X86)
// SSE2 floor: truncate (cvttps), step down where truncation went up; |x| >= 2^23 (inf, NaN) is kept
BIDOO_DSP_INLINE float4 floor (float4 a, sse2_tag)
{
    const __m128 x = a.native();
    const __m128 t = _mm_cvtepi32_ps (_mm_cvttps_epi32 (x));
    const __m128 f = _mm_sub_ps (t, _mm_and_ps (_mm_cmpgt_ps (t, x), _mm_set1_ps (1.0f)));
    const __m128 sign = _mm_set1_ps (-0.0f);
    // integer compare of |x|'s bits, so NaN counts as big and is kept
    const __m128 big = _mm_castsi128_ps (_mm_cmpgt_epi32 (_mm_castps_si128 (_mm_andnot_ps (sign, x)), _mm_set1_epi32 (0x4affffff)));
    const __m128 fs = _mm_or_ps (f, _mm_and_ps (sign, x)); // floor (-0) = -0
    return float4 (_mm_or_ps (_mm_and_ps (big, x), _mm_andnot_ps (big, fs)));
}
#endif
#if defined(BIDOO_DSP_SIMD_SSE41)
BIDOO_DSP_INLINE float4 floor (float4 a, sse41_tag) { return float4 (_mm_floor_ps (a.native())); }
#endif
#if defined(BIDOO_DSP_SIMD_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
BIDOO_DSP_INLINE float4 floor (float4 a, neon_tag) { return float4 (vrndmq_f32 (a.native())); }
#endif
} // namespace detail

BIDOO_DSP_INLINE float4 floor (float4 a) { return detail::floor (a, best_tag {}); }

namespace detail
{
// square root, correctly rounded on every backend (IEEE 754 asks it of std::sqrt, sqrtps and fsqrt alike),
// so all give the same bits; a negative lane gives a NaN (its sign and payload may differ)
BIDOO_DSP_INLINE float4 sqrt (float4 a, generic_tag)
{
    const float r[4] = { std::sqrt (a[0]), std::sqrt (a[1]), std::sqrt (a[2]), std::sqrt (a[3]) };
    return unchecked_load_f4 (r);
}
#if defined(BIDOO_DSP_SIMD_X86)
BIDOO_DSP_INLINE float4 sqrt (float4 a, sse2_tag) { return float4 (_mm_sqrt_ps (a.native())); }
#endif
#if defined(BIDOO_DSP_SIMD_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
BIDOO_DSP_INLINE float4 sqrt (float4 a, neon_tag) { return float4 (vsqrtq_f32 (a.native())); }
#endif
} // namespace detail

BIDOO_DSP_INLINE float4 sqrt (float4 a) { return detail::sqrt (a, best_tag {}); }

// the backend this translation unit uses, for tests and bench names
inline const char* backendName()
{
#if defined(BIDOO_DSP_SIMD_BACKEND_VECEXT)
    return "vector extensions";
#elif defined(BIDOO_DSP_SIMD_BACKEND_MSVC_SSE)
    return "MSVC SSE intrinsics";
#else
    return "scalar";
#endif
}
} // inline namespace of the backend
} // namespace bidoo::dsp::simd
