#pragma once

#include <windows.h>
#include <algorithm>
#include <DirectXMath.h>

namespace radar {
// Source-over on premultiplied Windows DIB pixels. All paths use identical
// rounded division by 255. A row may begin unaligned or end at a page boundary.
inline void blendSpan(DWORD* dst, int n, DWORD src) noexcept {
    if (n <= 0 || !src) return;
    const DWORD inv = 255 - (src >> 24);
    if (!inv) { std::fill_n(dst, n, src); return; }
    int i = 0;
#if defined(_XM_SSE_INTRINSICS_)
    if (n >= 4) {
        const auto factor = _mm_set1_epi16(static_cast<short>(inv));
        const auto paint = _mm_set1_epi32(static_cast<int>(src));
        const auto scale = [factor](__m128i words) {
            const auto m = _mm_add_epi16(_mm_mullo_epi16(words, factor), _mm_set1_epi16(128));
            return _mm_srli_epi16(_mm_add_epi16(m, _mm_srli_epi16(m, 8)), 8);
        };
        for (; i <= n - 4; i += 4) {
            auto* row = reinterpret_cast<__m128i*>(dst + i);
            const auto pixels = _mm_loadu_si128(row);
            const auto lo = scale(_mm_unpacklo_epi8(pixels, _mm_setzero_si128()));
            const auto hi = scale(_mm_unpackhi_epi8(pixels, _mm_setzero_si128()));
            _mm_storeu_si128(row, _mm_add_epi8(paint, _mm_packus_epi16(lo, hi)));
        }
    }
#elif defined(_XM_ARM_NEON_INTRINSICS_)
    if (n >= 4) {
        const auto factor = vdup_n_u8(static_cast<unsigned char>(inv));
        const auto paint = vreinterpretq_u8_u32(vdupq_n_u32(src));
        const auto scale = [factor](uint8x8_t bytes) {
            const auto m = vaddq_u16(vmull_u8(bytes, factor), vdupq_n_u16(128));
            return vshrn_n_u16(vaddq_u16(m, vshrq_n_u16(m, 8)), 8);
        };
        for (; i <= n - 4; i += 4) {
            auto* row = reinterpret_cast<unsigned char*>(dst + i);
            const auto pixels = vld1q_u8(row);
            const auto scaled = vcombine_u8(scale(vget_low_u8(pixels)), scale(vget_high_u8(pixels)));
            vst1q_u8(row, vaddq_u8(paint, scaled));
        }
    }
#endif
    // Single pixels, including all antialiased fringes and short tails.
    constexpr DWORD mask = 0x00ff00ff;
    const auto scale = [inv](DWORD v) {
        const DWORD m = (v & mask) * inv + 0x00800080;
        return ((m + ((m >> 8) & mask)) >> 8) & mask;
    };
    for (; i < n; ++i) {
        const DWORD d = dst[i];
        dst[i] = src + scale(d) + (scale(d >> 8) << 8);
    }
}
} // namespace radar
