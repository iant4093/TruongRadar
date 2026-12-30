#pragma once

#include "blend.h"
#include "flatspan.h"
#include <algorithm>
#include <cmath>

namespace radar::halo {
// Each source-over rounds to 8 bits. Combining the inks into a single
// translucent source would change the result on a grid line or another cue.
struct Layers {
    DWORD glow, keyline, fill;

    DWORD over(DWORD dst) const noexcept {
        if (glow) dst = blendPixel(dst, glow);
        if (keyline) dst = blendPixel(dst, keyline);
        if (fill) dst = blendPixel(dst, fill);
        return dst;
    }
};

// The three concentric strokes have the same centerline. Walk the widest
// visible band once, sharing each radial distance and reflected coverage.
template<class Surface, class Point, class Cue>
void draw(const Surface& cv, Point c, float radius, const Cue& q) noexcept {
    const float glow = q.glow.a > 0 ? .5f * (q.width + q.outline * 6 + 1) : 0.f;
    const float key = q.contrast && q.keyline.a > 0 ? .5f * (q.width + 2 * q.outline + 1) : 0.f;
    const float fill = .5f * (q.width + 1);
    const float outer = std::max({glow, key, fill});
    const float cx = c.x - cv.origin.x - .5f;
    const float cy = c.y - cv.origin.y - .5f;
    const float maxD = radius + outer;
    const float minD = std::max(0.f, radius - outer);
    const int first = std::max(0, int(std::ceil(cy - maxD)));
    const int last = std::min(cv.h - 1, int(std::floor(cy + maxD)));
    if (first > last || cv.w <= 0) return;

    const Layers solid{glow > 0 ? cv.pack(q.glow) : 0, key > 0 ? cv.pack(q.keyline) : 0,
                       cv.pack(q.fill)};
    // Edge overlays have a separate halo layer. In arc overlays the halo
    // radius is at most .60 R. Every arc has weight <= .25 R and its ink
    // reaches at most .58 weight + 7 outlines + 1 inward, including the
    // high-contrast minimum. Thus the nearest arc starts beyond 1.42 times
    // this radius minus the outline allowance. Arrows are painted later.
    const bool isolated = cv.transparent && outer + 7.f * q.outline + 2.f < .42f * radius;
    // For a panel or a tight overlay the sample is only a hint. Check
    // every destination before reusing a precomposited color.
    const DWORD background = isolated ? 0 : cv.pixels[0];
    const DWORD lit = blendPixel(background, solid.glow);
    const DWORD lined = blendPixel(lit, solid.keyline);
    const DWORD tinted = blendPixel(lined, solid.fill);
    const bool reflectY = first + last == 2.f * cy;
    const int stop = reflectY ? (first + last) / 2 : last;
    const int mid = int(std::ceil(cx));
    const int flip = int(2.f * cx);
    const bool reflectX = flip == 2.f * cx;
    // In a centered transparent square the upper octant has the same
    // background, coverage and rounding as the one across the diagonal.
    // Limit reuse to half-integer centers with exactly representable
    // squared distances. Keep solid runs contiguous in both octants.
    const bool diagonal = isolated && cv.w == cv.h && cv.w <= 2048 && !(cv.w & 1) &&
        reflectY && first + last == cv.w - 1 && reflectX && flip == cv.w - 1;
    for (int y = first; y <= stop; ++y) {
        const float dy = cy - y;
        const float farX = std::sqrt(std::max(0.f, maxD * maxD - dy * dy));
        const float nearX = std::sqrt(std::max(0.f, minD * minD - dy * dy));
        DWORD* row = cv.pixels + y * cv.w;
        DWORD* other = reflectY && y * 2 < first + last ? cv.pixels + (first + last - y) * cv.w : nullptr;
        const auto band = [&](int l, int r, bool mirror) {
            // On each half-row distance to the center is monotone. Peel
            // both ends until even the innermost stroke has full coverage.
            const auto fringe = [&](int x) {
                const float dx = cx - x;
                const float d = std::abs(std::sqrt(dx * dx + dy * dy) - radius);
                if (fill - d >= 1.f) return false;
                if (isolated && mirror && other) {
                    // Only one layer can have fractional coverage. Reuse
                    // the fully rounded result underneath that layer.
                    DWORD value;
                    if (diagonal && flip - x < y)
                        value = cv.pixels[(flip - x) * cv.w + y];
                    else if (d < fill)
                        value = blendPixel(lined, cv.pack(q.fill, fill - d));
                    else if (d < key)
                        value = key - d >= 1.f ? lined : blendPixel(lit, cv.pack(q.keyline, key - d));
                    else
                        value = glow - d >= 1.f ? lit : glow > d ? cv.pack(q.glow, glow - d) : 0;
                    row[x] = row[flip - x] = other[x] = other[flip - x] = value;
                    return true;
                }
                const auto ink = [&](float reach, const auto& color, DWORD full) {
                    const float a = reach - d;
                    return a >= 1.f ? full : a > 0.f ? cv.pack(color, a) : DWORD{0};
                };
                const Layers src{ink(glow, q.glow, solid.glow), ink(key, q.keyline, solid.keyline),
                                 ink(fill, q.fill, solid.fill)};
                // The radii differ by at least one pixel. When the fill
                // ramp begins, any enabled outlines already have full
                // coverage. Reuse their rounded intermediate colors.
                const DWORD value = src.fill ? blendPixel(lined, src.fill) :
                                    src.keyline ? blendPixel(lit, src.keyline) :
                                    src.glow == solid.glow ? lit : blendPixel(background, src.glow);
                const auto apply = [&](DWORD& pixel) {
                    pixel = isolated || pixel == background ? value : src.over(pixel);
                };
                apply(row[x]);
                if (other) apply(other[x]);
                if (mirror) {
                    apply(row[flip - x]);
                    if (other) apply(other[flip - x]);
                }
                return true;
            };
            while (l < r && fringe(l)) ++l;
            while (l < r && fringe(r - 1)) --r;
            if (l == r) return;
            const auto span = [&](DWORD* p) {
                if (isolated) {
                    std::fill_n(p, r - l, tinted);
                    return;
                }
                paintFlatSpan(p, r - l, background, tinted,
                              [&](DWORD pixel) { return solid.over(pixel); });
            };
            span(row + l);
            if (other) span(other + l);
            if (mirror) {
                const int start = flip + 1 - r;
                span(row + start);
                if (other) span(other + start);
            }
        };
        const int left = std::max(0, int(std::ceil(cx - farX)));
        const int leftEnd = std::min({cv.w, mid, int(std::floor(cx - nearX)) + 1});
        const int right = std::max({0, mid, int(std::ceil(cx + nearX))});
        const int rightEnd = std::min(cv.w, int(std::floor(cx + farX)) + 1);
        const bool mirror = reflectX && left + rightEnd == flip + 1 && leftEnd + right == flip + 1;
        if (!mirror && left < leftEnd) band(left, leftEnd, false);
        if (right < rightEnd) band(right, rightEnd, mirror);
    }
}
} // namespace radar::halo
