#pragma once

#include "blend.h"
#include "flatspan.h"
#include <cmath>
#include <cstring>

namespace radar {
namespace edge {
// Pixel bounds are inclusive on the left and exclusive on the right.
// Keep both endpoints exact, including negative coordinates when a corner
// crosses a window boundary. These coordinates fit in a signed pixel index.
inline int first(float v) noexcept {
    const int truncated = static_cast<int>(v);
    return truncated + (v > truncated);
}
inline int past(float v) noexcept {
    const int truncated = static_cast<int>(v);
    return truncated + (v >= truncated);
}
} // namespace edge

// The straight part of a rounded strip repeats one cross-section. Horizontal
// caps share those rows. Vertical caps occupy only rows outside the body.
template<class Canvas, class Point, class Cue>
bool paintStripBody(Canvas& cv, Point a, Point b, const Cue& q, bool clear = false) {
    const bool horizontal = a.y == b.y;
    if (!horizontal && a.x != b.x) return false;
    const float from = horizontal ? std::min(a.x,b.x) - cv.origin.x : std::min(a.y,b.y) - cv.origin.y;
    const float to = horizontal ? std::max(a.x,b.x) - cv.origin.x : std::max(a.y,b.y) - cv.origin.y;
    const float center = (horizontal ? a.y - cv.origin.y : a.x - cv.origin.x) - .5f;
    const float start = from - .5f, stop = to - .5f;
    const int extent = horizontal ? cv.w : cv.h;
    const int begin = std::max(0, edge::first(start));
    const int end = std::min(extent, edge::past(stop));
    const int length = end - begin;
    const float reach = .5f * (q.width + 5 * q.outline + 1);
    const int first = std::max(0, edge::first(center - reach));
    const int last = std::min(horizontal ? cv.h : cv.w, edge::past(center + reach));
    const int width = last - first;
    if (width <= 0) return true;
    // Each corner belongs to two windows. Reject the other arm only when
    // even its rounded endpoint cannot land on a pixel of this window.
    if (start - reach > extent || stop + reach < -1.f) return true;
    // Short or very thick strokes are cheaper to draw with the regular path.
    constexpr int limit = 64;
    if (length < 12 || width > limit) return false;

    DWORD layers[limit][4]{};
    int count = 0;
    const float x0 = horizontal ? start : center;
    const float x1 = horizontal ? stop : center;
    const auto stroke = [&](auto color, float size) {
        if (color.a <= 0) return;
        const float outer = .5f * (size + 1);
        const float half = horizontal ? outer : std::sqrt(outer * outer);
        const int low = std::max(first, edge::first(center - half));
        const int high = std::min(last, edge::past(center + half));
        // The line renderer rounds the two ends of the fully covered
        // vertical span in pixel space. Preserve that rounding at large x.
        const float inner = std::max(0.f, outer - 1);
        const float full = std::sqrt(inner * inner);
        const int solidBegin = horizontal ? low : std::max(low, edge::first(center - full));
        const int solidEnd = horizontal ? low : std::min(high, edge::past(center + full));
        const DWORD solid = cv.pack(color);
        const auto inkAt = [&](float distance) {
            const float alpha = outer - distance;
            return alpha >= 1.f ? solid : alpha > 0.f ? cv.pack(color, alpha) : 0;
        };
        // Preserve the generic line rasterizer's clipped inner and outer
        // bounds. Only the fringe needs a fresh distance and color.
        const auto cap = [&](int y, float d, DWORD ink) {
            const float dy2 = d * d;
            const float dx = std::sqrt(std::max(0.f, outer * outer - dy2));
            const float flat = std::sqrt(std::max(0.f, inner * inner - dy2));
            auto* row = cv.pixels + y * cv.w;
            const auto fringe = [&](int x, float delta) {
                const DWORD src = inkAt(std::sqrt(delta * delta + dy2));
                row[x] = blendPixel(row[x], src);
            };
            const int left = std::max(0, edge::first(x0 - dx));
            const int right = std::min(cv.w, edge::past(x1 + dx));
            if (left >= right) return;
            const int l = std::clamp(edge::first(x0 - flat), left, right);
            const int r = std::clamp(edge::past(x1 + flat), l, right);
            for (int x = left; x < l; ++x) fringe(x, x0 - x);
            if (horizontal) {
                if (begin > l) cv.span(row + l, begin - l, ink);
                if (end < r) cv.span(row + end, r - end, ink);
            } else if (l < r) cv.span(row + l, r - l, ink);
            for (int x = r; x < right; ++x) fringe(x, x - x1);
        };
        if (horizontal) {
            for (int pos = low; pos < high; ++pos) {
                const float d = std::abs(center - pos);
                const DWORD ink = inkAt(d);
                layers[pos - first][count] = ink;
                if (begin || end < cv.w) cap(pos, d, ink);
            }
        } else {
            for (int pos = low; pos < high; ++pos) {
                const float d = center - pos;
                layers[pos - first][count] = pos >= solidBegin && pos < solidEnd
                    ? solid : inkAt(std::sqrt(d * d));
            }
            const int top = std::max(0, edge::first(start - outer));
            const int bottom = std::min(cv.h, edge::past(stop + outer));
            for (int y = top; y < begin; ++y) {
                const float d = start - y;
                cap(y, d, inkAt(d));
            }
            for (int y = end; y < bottom; ++y) {
                const float d = y - stop;
                cap(y, d, inkAt(d));
            }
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
    // A wide bar has a long interior run of identical cross-sections.
    // Reuse the previous result only if every input byte is unchanged.
    DWORD prevBase{}, prevInk{};
    const auto repeated = [&](DWORD base, int pos) {
        if (!pos || base != prevBase ||
            std::memcmp(layers[pos], layers[pos - 1], sizeof layers[0])) {
            prevBase = base;
            prevInk = composite(base,pos);
        }
        return prevInk;
    };
    if (horizontal) {
        for (int pos = 0; pos < width; ++pos) {
            DWORD* row = cv.pixels + (first + pos) * cv.w + begin;
            if (clear) {
                std::fill_n(row, length, repeated(0,pos));
                continue;
            }
            // Avoid choosing a one-pixel vertical grid line as the hint.
            const auto* sample = row + length / 3;
            const DWORD base = sample[0] == sample[1] ? sample[0] : sample[2];
            paintFlatSpan(row, length, base, repeated(base, pos),
                          [&](DWORD pixel) { return composite(pixel, pos); });
        }
    } else {
        DWORD before[limit], after[limit];
        const auto bytes = sizeof(DWORD) * width;
        if (clear) {
            for (int x=0;x<width;++x) after[x]=repeated(0,x);
            for (int y=begin;y<end;++y)
                std::memcpy(cv.pixels+y*cv.w+first,after,bytes);
            return true;
        }
        std::memcpy(before, cv.pixels + (begin + length / 3) * cv.w + first, bytes);
        for (int x = 0; x < width; ++x) after[x] = repeated(before[x], x);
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
