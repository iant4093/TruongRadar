#pragma once

#include "blend.h"
#include <cstddef>

namespace radar {
namespace half_detail {
// Accumulate all four samples before rounding, including alpha. Rounding
// two successive pairwise averages would bias faint antialiased edges.
template<bool composite>
inline void row(DWORD* out, const DWORD* background, const DWORD* top, int w, int stride) noexcept {
    const DWORD* bottom = top + stride;
    int x = 0;
#if defined(_XM_SSE_INTRINSICS_)
    const auto pair = [&](int col) {
        const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(top + col));
        const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bottom + col));
        const auto zero = _mm_setzero_si128();
        const auto lo = _mm_add_epi16(_mm_unpacklo_epi8(a,zero), _mm_unpacklo_epi8(b,zero));
        const auto hi = _mm_add_epi16(_mm_unpackhi_epi8(a,zero), _mm_unpackhi_epi8(b,zero));
        const auto sum = _mm_add_epi16(_mm_unpacklo_epi64(lo,hi), _mm_unpackhi_epi64(lo,hi));
        return _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16(2)), 2);
    };
    for (; x <= w - 8; x += 8) {
        auto pixels = _mm_packus_epi16(pair(x), pair(x + 4));
        if constexpr (composite) {
            const auto base = _mm_loadu_si128(reinterpret_cast<const __m128i*>(background + x / 2));
            const auto inv = _mm_sub_epi32(_mm_set1_epi32(255), _mm_srli_epi32(pixels,24));
            const auto factors = _mm_or_si128(inv, _mm_slli_epi32(inv,16));
            const auto scale = [&](const __m128i channels) {
                const auto m = _mm_add_epi16(_mm_mullo_epi16(channels,factors), _mm_set1_epi16(128));
                // high16(m * 257) == (m + (m >> 8)) >> 8
                return _mm_mulhi_epu16(m, _mm_set1_epi16(257));
            };
            const auto rb = scale(_mm_and_si128(base, _mm_set1_epi16(255)));
            const auto ga = scale(_mm_srli_epi16(base,8));
            pixels = _mm_add_epi8(pixels, _mm_or_si128(rb, _mm_slli_epi16(ga,8)));
        }
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x / 2), pixels);
    }
#elif defined(_XM_ARM_NEON_INTRINSICS_)
    for (; x <= w - 16; x += 16) {
        const auto a = vld4q_u8(reinterpret_cast<const unsigned char*>(top + x));
        const auto b = vld4q_u8(reinterpret_cast<const unsigned char*>(bottom + x));
        uint8x8x4_t pixels;
        for (int c = 0; c < 4; ++c) {
            const auto sum = vpadalq_u8(vpaddlq_u8(a.val[c]), b.val[c]);
            pixels.val[c] = vrshrn_n_u16(sum, 2);
        }
        if constexpr (composite) {
            // Alpha is already in a separate vector. Share it across
            // B, G, R and A without storing and reloading the tile.
            const auto base = vld4_u8(reinterpret_cast<const unsigned char*>(background + x / 2));
            const auto inv = vmvn_u8(pixels.val[3]);
            for (int c = 0; c < 4; ++c) {
                const auto m = vmull_u8(base.val[c], inv);
                const auto scaled = vraddhn_u16(m, vrshrq_n_u16(m,8));
                pixels.val[c] = vadd_u8(pixels.val[c], scaled);
            }
        }
        vst4_u8(reinterpret_cast<unsigned char*>(out + x / 2), pixels);
    }
#endif
    for (; x < w; x += 2) {
        // The two sums occupy separate 16-bit lanes.
        const auto average = [&](int shift) {
            constexpr DWORD mask = 0x00ff00ffu;
            const DWORD sum = ((top[x] >> shift) & mask) + ((top[x + 1] >> shift) & mask)
                + ((bottom[x] >> shift) & mask) + ((bottom[x + 1] >> shift) & mask);
            return ((sum + 0x00020002u) >> 2) & mask;
        };
        const DWORD pixel = average(0) | (average(8) << 8);
        if constexpr (composite) out[x / 2] = blendPixel(background[x / 2], pixel);
        else out[x / 2] = pixel;
    }
}
} // namespace half_detail

// Two rows of premultiplied BGRA with even source width and stride in
// pixels. Write w/2 filtered pixels directly over the matching guide row.
inline void halfOver(DWORD* dst, const DWORD* background, const DWORD* src, int w, int stride) noexcept {
    half_detail::row<true>(dst, background, src, w, stride);
}

// Positive, even source dimensions. The output rows are tightly packed.
inline void halfImage(DWORD* out, const DWORD* src, int w, int h, int stride=0) noexcept {
    if (!stride) stride=w;
    for (int y = 0; y < h; y += 2) {
        half_detail::row<false>(out, nullptr, src + static_cast<std::size_t>(y) * stride, w, stride);
        out += w / 2;
    }
}
} // namespace radar
