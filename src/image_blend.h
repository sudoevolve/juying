#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace jy {
// Mix non-premultiplied RGBA buffers with the same 0..256 weight and rounding
// as the original per-byte crossfade. Four independent 16-bit lanes fit in a
// uint64_t: 255*256+128 < 65536, so no carry can cross a channel boundary.
// This portable path also accelerates ARM64, without a platform SIMD dependency.
inline void crossfade_rgba(const uint8_t* from, const uint8_t* target,
                           uint8_t* output, size_t count, unsigned weight) {
    constexpr uint64_t mask = 0x00ff00ff00ff00ffULL;
    constexpr uint64_t round = 0x0080008000800080ULL;
    const uint64_t inverse = 256-weight;
    size_t i = 0;
    for (; i+8 <= count; i += 8) {
        uint64_t a,b;
        std::memcpy(&a,from+i,8); std::memcpy(&b,target+i,8);
        const uint64_t even = (a&mask)*inverse + (b&mask)*weight + round;
        const uint64_t odd = ((a>>8)&mask)*inverse + ((b>>8)&mask)*weight + round;
        const uint64_t result = ((even>>8)&mask) | (odd & (mask<<8));
        std::memcpy(output+i,&result,8);
    }
    for (; i < count; ++i) output[i] = uint8_t((from[i]*inverse + target[i]*weight + 128)>>8);
}
} // namespace jy
