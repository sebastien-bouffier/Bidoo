#pragma once

// A heap array aligned for SIMD (64 bytes: AVX-512 and cache lines), zeroed on allocation.
// Allocate in prepare(), never on the audio thread. Replaces the AlignedFloats copies in
// Bando, Crame, Egau, Sifflo and Peneque.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>

namespace bidoo::dsp
{
template <typename T>
class AlignedBuffer
{
public:
    static constexpr std::size_t kAlignment = 64;

    AlignedBuffer() noexcept = default;
    explicit AlignedBuffer (std::size_t n) { allocate (n); }
    ~AlignedBuffer() { release(); }

    AlignedBuffer (AlignedBuffer&& o) noexcept : ptr (std::exchange (o.ptr, nullptr)), count (std::exchange (o.count, 0)) {}
    AlignedBuffer& operator= (AlignedBuffer&& o) noexcept
    {
        if (this != &o)
        {
            release();
            ptr = std::exchange (o.ptr, nullptr);
            count = std::exchange (o.count, 0);
        }
        return *this;
    }
    AlignedBuffer (const AlignedBuffer&) = delete;
    AlignedBuffer& operator= (const AlignedBuffer&) = delete;

    // Resizes and zeroes (the old content is lost).
    void allocate (std::size_t n)
    {
        release();
        if (n == 0)
            return;
        // over-allocated and aligned by hand: aligned operator new needs macOS 10.13 (VCV Rack builds for 10.9)
        void* raw = ::operator new (n * sizeof (T) + kAlignment + sizeof (void*));
        const auto at = (reinterpret_cast<std::uintptr_t> (raw) + sizeof (void*) + kAlignment - 1) & ~(std::uintptr_t) (kAlignment - 1);
        ptr = reinterpret_cast<T*> (at);
        reinterpret_cast<void**> (ptr)[-1] = raw;
        count = n;
        clear();
    }

    void clear() noexcept
    {
        if (ptr != nullptr)
            std::memset (static_cast<void*> (ptr), 0, count * sizeof (T));
    }

    T* data() noexcept { return ptr; }
    const T* data() const noexcept { return ptr; }
    std::size_t size() const noexcept { return count; }
    T& operator[] (std::size_t i) noexcept { return ptr[i]; }
    const T& operator[] (std::size_t i) const noexcept { return ptr[i]; }
    T* begin() noexcept { return ptr; }
    T* end() noexcept { return ptr + count; }

private:
    void release() noexcept
    {
        if (ptr != nullptr)
            ::operator delete (reinterpret_cast<void**> (ptr)[-1]);
        ptr = nullptr;
        count = 0;
    }

    T* ptr = nullptr;
    std::size_t count = 0;
};
} // namespace bidoo::dsp
