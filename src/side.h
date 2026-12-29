#pragma once

#include <algorithm>
#include <array>

namespace radar {
// A decision from one analysis window. Never infer a lead by comparing
// independent peak holds, which can have come from different sounds.
struct SideCue {
    // -1 means quiet or no new reading. 0 means audible but ambiguous.
    int index=-1;
    float level{}, accent{};
};

inline SideCue clearSide(const std::array<float,9>& levels,
                         const std::array<float,9>& accents, int previous=-1) noexcept {
    const int left=levels[0]>levels[7]?0:7;
    const int right=levels[2]>levels[3]?2:3;
    const int l=levels[6]>levels[left]?6:left;
    const int r=levels[4]>levels[right]?4:right;
    const bool fromLeft=levels[l]>levels[r];
    const int winner=fromLeft?l:r;
    const int side=fromLeft?7:3;
    const float strength=levels[winner];
    // Before sensitivity or persistence, one unit spans -72 to 0 dBFS.
    // Ignore very low levels (< -54 dBFS). A side must lead by 4 dB to
    // appear. Keep it down to 3 dB to prevent flicker at the boundary.
    if (strength < .25f) return {};
    const float margin=strength-levels[fromLeft?r:l];
    if (margin*72.f < (previous==side?3.f:4.f)) return {0};
    return {side,strength,accents[winner]};
}
}
