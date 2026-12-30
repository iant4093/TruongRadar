#include "half.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <vector>

namespace {
DWORD reference(const DWORD* p, int stride) {
    DWORD result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const auto component = [&](DWORD v) { return (v >> shift) & 255u; };
        const DWORD total = component(p[0]) + component(p[1]) +
                            component(p[stride]) + component(p[stride + 1]);
        result |= ((total + 2) / 4) << shift;
    }
    return result;
}

DWORD over(DWORD background, DWORD src) {
    const DWORD inv = 255 - (src >> 24);
    DWORD result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const DWORD base = (background >> shift) & 255u;
        const DWORD color = (src >> shift) & 255u;
        result |= (color + (base * inv + 127u) / 255u) << shift;
    }
    return result;
}

void check(int width, int height, unsigned offset, int pad) {
    constexpr DWORD guard = 0x89abcdefu;
    const int w = width * 2, h = height * 2, stride = w + pad;
    // No spare bytes past the last active source pixel.
    const int count = (h - 1) * stride + w;
    std::vector<DWORD> src(count + offset), dst(width * height + 5, guard);
    DWORD* input = src.data() + offset;
    DWORD* output = dst.data() + 4 - offset;
    DWORD state = 0x2357541du + offset;
    for (int i = 0; i < count; ++i) {
        state = state * 1664525u + 1013904223u;
        switch (i % 13) {
        case 0: input[i] = 0; break;
        case 1: input[i] = 0xffffffffu; break;
        case 2: input[i] = 0x01010101u; break;
        case 3: input[i] = 0x80ff0000u; break;
        case 4: input[i] = 0xfe00fefeu; break;
        default: input[i] = state; break;
        }
    }
    const auto original = src;
    radar::halfImage(output, input, w, h, pad ? stride : 0);
    assert(src == original);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            assert(output[y * width + x] == reference(input + y * 2 * stride + x * 2, stride));
    for (unsigned i = 0; i < 4 - offset; ++i) assert(dst[i] == guard);
    for (unsigned i = 0; i <= offset; ++i) assert(output[width * height + i] == guard);

    // Use premultiplied input for composition, including transparent and
    // opaque samples. Keep arbitrary bytes for the guide so all lanes vary.
    for (int i = 0; i < count; ++i) {
        const DWORD p = input[i], alpha = p >> 24;
        DWORD color = alpha << 24;
        for (unsigned k = 0; k < 24; k += 8)
            color |= ((((p >> k) & 255u) * alpha + 127u) / 255u) << k;
        input[i] = color;
    }
    const auto* guide = original.data() + offset;
    for (int y = 0; y < height; ++y) {
        const DWORD* top = input + y * 2 * stride;
        radar::halfOver(output + y * width, guide + y * width, top, w, stride);
        for (int x = 0; x < width; ++x) {
            const int i = y * width + x;
            assert(output[i] == over(guide[i], reference(top + x * 2, stride)));
        }
    }
    for (unsigned i = 0; i < 4 - offset; ++i) assert(dst[i] == guard);
    for (unsigned i = 0; i <= offset; ++i) assert(output[width * height + i] == guard);
}
}

int wmain() {
    // All possible channel sums, including transparent, opaque and every
    // half-way tie. The final few outputs use the scalar remainder.
    constexpr int n = 1021;
    DWORD sums[4 * n], result[n];
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < 4; ++j)
            sums[2 * i + j % 2 + (j / 2) * 2 * n] = 0x01010101u * std::clamp(i - j * 255, 0, 255);
    radar::halfImage(result, sums, 2 * n, 2);
    for (int i = 0; i < n; ++i) assert(result[i] == 0x01010101u * ((i + 2) / 4));
    // Exercise all 65,536 combinations of guide component and source alpha,
    // including the rounding boundaries of the SIMD divide-by-255 paths.
    DWORD guide[256];
    for (int i = 0; i < 256; ++i) guide[i] = 0x01010101u * i;
    for (DWORD a = 0; a < 256; ++a) {
        const DWORD src = a * 0x01010101u;
        std::fill_n(sums, 1024, src);
        radar::halfOver(result, guide, sums, 512, 512);
        for (int i = 0; i < 256; ++i) assert(result[i] == over(guide[i], src));
    }
    for (unsigned offset = 0; offset < 4; ++offset) {
        for (int width = 1; width <= 39; ++width)
            for (int height : {1, 2, 3, 7, 18})
                for (int pad : {0, 1, 37, 608}) check(width, height, offset, pad);
        check(337, 319, offset, 0);
    }
    std::puts("PASS  Half-size BGRA and composition, 3124 aligned and unaligned images, padded strides and scalar tails");
    return 0;
}
