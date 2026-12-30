#pragma once

#include "blend.h"
#include "flatspan.h"
#include <cmath>
#include <cstring>

namespace radar {
// The straight part of a rounded strip repeats one cross-section. Keep the
// original scan converter for both caps, including caps clipped by an adjacent
// edge window. Only the pixels between the two endpoint centers belong here.
template<class Canvas, class Point, class Cue>
bool paintStripBody(Canvas& cv, Point a, Point b, const Cue& q, bool clear = false) {
    const bool horizontal = a.y == b.y;
    if (!horizontal && a.x != b.x) return false;
    const float from = horizontal ? std::min(a.x,b.x) - cv.origin.x : std::min(a.y,b.y) - cv.origin.y;
    const float to = horizontal ? std::max(a.x,b.x) - cv.origin.x : std::max(a.y,b.y) - cv.origin.y;
    const float center = (horizontal ? a.y - cv.origin.y : a.x - cv.origin.x) - .5f;
    const int begin = std::max(0, int(std::ceil(from - .5f)));
    const int end = std::min(horizontal ? cv.w : cv.h, int(std::floor(to - .5f)) + 1);
    const int length = end - begin;
    const float reach = .5f * (q.width + 5 * q.outline + 1);
    const int first = std::max(0, int(std::ceil(center - reach)));
    const int last = std::min(horizontal ? cv.h : cv.w, int(std::floor(center + reach)) + 1);
    const int width = last - first;
    if (width <= 0) return true;
    // Short or very thick strokes are cheaper to draw with the regular path.
    constexpr int limit = 64;
    if (length < 24 || width > limit) return false;

    DWORD layers[limit][4]{};
    int count = 0;
    const auto stroke = [&](auto color, float size) {
        if (color.a <= 0) return;
        cv.line(a, b, color, size, true, true);
        const float outer = .5f * (size + 1);
        const float half = horizontal ? outer : std::sqrt(outer * outer);
        const int low = std::max(first, int(std::ceil(center - half)));
        const int high = std::min(last, int(std::floor(center + half)) + 1);
        // The line renderer rounds the two ends of the fully covered
        // vertical span in pixel space. Preserve that rounding at large x.
        const float inner = std::max(0.f, outer - 1);
        const float full = std::sqrt(inner * inner);
        const int solidBegin = horizontal ? low : std::max(low, int(std::ceil(center - full)));
        const int solidEnd = horizontal ? low : std::min(high, int(std::floor(center + full)) + 1);
        const DWORD solid = cv.pack(color);
        for (int pos = low; pos < high; ++pos) {
            const float d = std::abs(center - pos);
            const float distance = horizontal ? d : std::sqrt(d * d);
            layers[pos - first][count] = (pos >= solidBegin && pos < solidEnd)
                ? solid : cv.pack(color, std::clamp(outer - distance, 0.f, 1.f));
        }
        ++count;
    };
    stroke(q.glow, q.width + 5 * q.outline);
    if (q.emphasize) stroke(q.highlight, q.width + 3.5f * q.outline);
    if (q.contrast) stroke(q.keyline, q.width + 2 * q.outline);
    stroke(q.fill, q.width);

    // Keep the exact source-over rounding after each layer. The overlay is
    // normally transparent, while the panels also have grid lines, guides and
    // possibly other cues. Reuse a result only for identical destination bits.
    const auto composite = [&](DWORD value, int pos) {
        for (int i = 0; i < count; ++i) value = blendPixel(value, layers[pos][i]);
        return value;
    };
    if (horizontal) {
        for (int pos = 0; pos < width; ++pos) {
            DWORD* row = cv.pixels + (first + pos) * cv.w + begin;
            if (clear) {
                std::fill_n(row, length, composite(0,pos));
                continue;
            }
            // Avoid choosing a one-pixel vertical grid line as the hint.
            const auto* sample = row + length / 3;
            const DWORD base = sample[0] == sample[1] ? sample[0] : sample[2];
            paintFlatSpan(row, length, base, composite(base, pos),
                          [&](DWORD pixel) { return composite(pixel, pos); });
        }
    } else {
        DWORD before[limit], after[limit];
        const auto bytes = sizeof(DWORD) * width;
        if (clear) {
            for (int x=0;x<width;++x) after[x]=composite(0,x);
            for (int y=begin;y<end;++y)
                std::memcpy(cv.pixels+y*cv.w+first,after,bytes);
            return true;
        }
        std::memcpy(before, cv.pixels + (begin + length / 3) * cv.w + first, bytes);
        for (int x = 0; x < width; ++x) after[x] = composite(before[x], x);
        for (int y = begin; y < end; ++y) {
            DWORD* row = cv.pixels + y * cv.w + first;
            if (!std::memcmp(row, before, bytes))
                std::memcpy(row, after, bytes);
            else
                for (int x = 0; x < width; ++x)
                    row[x] = row[x] == before[x] ? after[x] : composite(row[x], x);
        }
    }
    return true;
}
} // namespace radar
