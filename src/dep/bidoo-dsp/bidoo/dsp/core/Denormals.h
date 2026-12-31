#pragma once

// ScopedNoDenormals: while it lives, the CPU flushes denormal numbers (tiny values near zero)
// to zero, so filters and reverbs fading to silence don't slow the CPU down. It replaces
// ScopedNoDenormals and sets the same flags:
//  - x86 / x64: MXCSR flush-to-zero and denormals-are-zero;
//  - ARM64: the FPCR flush-to-zero bit.
// Put one at the top of every audio callback. It restores the previous state when it goes.

#include <cstdint>

#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
 #include <xmmintrin.h>
 #define BIDOO_DSP_X86 1
#elif defined(__aarch64__) || defined(_M_ARM64)
 #define BIDOO_DSP_ARM64 1
 #if defined(_MSC_VER) && ! defined(__clang__)
  #include <intrin.h>
 #endif
#endif

namespace bidoo::dsp
{
class ScopedNoDenormals
{
public:
    ScopedNoDenormals() noexcept
    {
#if defined(BIDOO_DSP_X86)
        previous = _mm_getcsr();
        _mm_setcsr ((unsigned int) (previous | 0x8040u)); // FTZ (bit 15) | DAZ (bit 6)
#elif defined(BIDOO_DSP_ARM64)
        previous = getFpcr();
        setFpcr (previous | (uint64_t (1) << 24)); // FZ
#endif
    }

    ~ScopedNoDenormals() noexcept
    {
#if defined(BIDOO_DSP_X86)
        _mm_setcsr ((unsigned int) previous);
#elif defined(BIDOO_DSP_ARM64)
        setFpcr (previous);
#endif
    }

    ScopedNoDenormals (const ScopedNoDenormals&) = delete;
    ScopedNoDenormals& operator= (const ScopedNoDenormals&) = delete;

private:
#if defined(BIDOO_DSP_ARM64)
    static uint64_t getFpcr() noexcept
    {
 #if defined(_MSC_VER) && ! defined(__clang__)
        return (uint64_t) _ReadStatusReg (ARM64_FPCR);
 #else
        uint64_t v;
        asm volatile ("mrs %0, fpcr" : "=r"(v));
        return v;
 #endif
    }

    static void setFpcr (uint64_t v) noexcept
    {
 #if defined(_MSC_VER) && ! defined(__clang__)
        _WriteStatusReg (ARM64_FPCR, (__int64) v);
 #else
        asm volatile ("msr fpcr, %0" : : "r"(v));
 #endif
    }
#endif

    uint64_t previous = 0;
};
} // namespace bidoo::dsp
