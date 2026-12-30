#pragma once

#include <algorithm>
#include <array>

namespace radar {
// Normalized on the same -72 to 0 dBFS scale as the measured increases.
inline float detectionFloor(int detection) noexcept {
    constexpr float floors[]{30.f/72.f,20.f/72.f,12.f/72.f}; // -42, -52, -60 dBFS
    return floors[std::clamp(detection,0,2)];
}

// A decision from one analysis window. Never infer a lead by comparing
// independent peak holds, which can have come from different sounds.
struct SideCue {
    // -1 means quiet or no new reading. 0 means audible but ambiguous.
    int index=-1;
    float level{}, accent{};

    bool operator==(const SideCue&) const = default;
};

struct SideHistory {
    int active=-1, pending=-1;
};

inline SideCue clearSide(const std::array<float,9>& levels,
                         const std::array<float,9>& accents, SideHistory* history=nullptr,
                         float floor=.25f, const std::array<float,9>* competition=nullptr) noexcept {
    const SideHistory prior=history?*history:SideHistory{};
    if (history) *history={};
    const int left=levels[0]>levels[7]?0:7;
    const int right=levels[2]>levels[3]?2:3;
    const int l=levels[6]>levels[left]?6:left;
    const int r=levels[4]>levels[right]?4:right;
    const bool fromLeft=levels[l]>levels[r];
    const int winner=fromLeft?l:r;
    const int side=fromLeft?7:3;
    const float strength=levels[winner];
    // Before sensitivity or persistence, one unit spans -72 to 0 dBFS.
    // Ignore very low levels (default -54 dBFS). A side must lead by 4 dB to
    // appear. Keep it down to 3 dB to prevent flicker at the boundary.
    if (strength < floor) return {};
    float other=levels[fromLeft?r:l];
    if (competition) {
        const auto& c=*competition;
        other=std::max(other,fromLeft ? std::max({c[2],c[3],c[4]}) : std::max({c[0],c[6],c[7]}));
    }
    const float leadDb=(strength-other)*72.f;
    if (leadDb < (prior.active==side?3.f:4.f)) return {0};
    // Ignore one-hop fluctuations near the threshold. A distinct impulse
    // (6 dB or more) still appears on its first hop. Static previews have
    // no history and show what a sustained lead would look like.
    if (history && leadDb<6.f && prior.active!=side && prior.pending!=side) {
        history->pending=side;
        return {0};
    }
    if (history) history->active=side;
    return {side,strength,accents[winner]};
}
}
