#pragma once
#include "config.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace radar {
inline bool mappable(const Frame& f) {
    if (f.channels==2) return f.mask==0 || f.mask==3 || f.mask==0x600;
    return f.channels > 2 && std::popcount(f.mask) == f.channels && !(f.mask & ~0x73fu);
}

// The stereo controls on a multichannel output expect front left and front
// right. A side-only stereo pair needs no conversion or surround controls.
inline bool checkableLayout(const Frame& f) {
    return mappable(f) && ((f.mask & 3) == 3 || (f.channels == 2 && f.mask == 0x600));
}

inline bool sameStream(const Frame& a, const Frame& b) {
    return a.running && b.running && !a.failed && !b.failed && a.streamId == b.streamId &&
           a.channels == b.channels && a.mask == b.mask;
}

// Coverage 0 is conservative on multi-channel endpoints until the player
// explicitly opts into the actual speaker map. Never infer bearings from stereo.
inline void applyCoverage(Frame& f, int coverage) {
    if (coverage == 2 || !mappable(f)) {
        for (auto* values : {&f.level, &f.accent}) {
            const float peak = *std::max_element(values->begin(), values->end());
            values->fill(0); (*values)[8] = peak;
        }
    } else if (coverage != 1 && f.channels > 2) {
        for (auto* v : {&f.level, &f.accent}) {
            auto a = *v;
            v->fill(0);
            (*v)[3] = std::max({a[2], a[3], a[4]});
            (*v)[7] = std::max({a[0], a[6], a[7]});
            (*v)[8] = std::max({a[1], a[5], a[8]});
        }
    }
}

inline bool clearSideEnabled(const Frame& f, const Profile& p) {
    return p.mode==3 && mappable(f) && p.coverage!=2 && (p.coverage==0 || f.channels==2);
}

inline void showSide(Frame& f, SideCue side) {
    f.level={}; f.accent={};
    if (side.index==7 || side.index==3) {
        f.level[side.index]=side.level;
        f.accent[side.index]=side.accent;
    }
}

// Both the silent demo and live capture use the selected directions before
// sensitivity is applied. Only live frames carry a timed history of peaks.
inline bool applyProfileCoverage(Frame& f, const Profile& p) {
    const bool filtered=clearSideEnabled(f,p);
    if (filtered) showSide(f,f.side);
    else applyCoverage(f,p.coverage);
    return filtered;
}

struct Envelope {
    Frame last;
    uint64_t time = 0;
    bool wasFiltered=false;
    Frame update(Frame f, const Profile& p, uint64_t now) {
        if (!f.running || f.failed) {
            *this = {};
            f.level = f.accent = {};
            return f;
        }
        const bool filtered=applyProfileCoverage(f,p);
        // A fresh cue replaces the old direction immediately. An audible
        // tie goes dark. Only silence or a missing hop gets a short fade.
        const bool same = sameStream(last, f) && f.discontinuities == last.discontinuities &&
            filtered==wasFiltered && (!filtered || f.side.index<0);
        const int trail=filtered?std::min(60,p.trail):p.trail;
        const float decay = same && trail ? float(now - time) / trail : 1.f;
        for (size_t i = 0; i != f.level.size(); ++i) {
            f.level[i] = std::clamp(std::max(f.level[i] * p.gain / 100.f, last.level[i] - decay), 0.f, 1.f);
            f.accent[i] = std::clamp(std::max(f.accent[i], last.accent[i] - 1.6f * decay), 0.f, 1.f);
        }
        last = f; time = now; wasFiltered=filtered;
        return f;
    }
};

// Visual demonstration only. There is no test playback here.
inline constexpr int sideCheckDemo = 4;
inline Frame example(uint64_t ms, int preset) {
    Frame f;
    f.running = true;
    f.channels = 8; f.mask = 0x63f; f.status = L"Silent preview";
    if (preset == 0) {
        const double t = ms / 1000.0;
        f.level[0] = static_cast<float>(0.74 + 0.15 * std::cos(3 * t));
        f.level[3] = static_cast<float>(0.41 + 0.15 * std::sin(2 * t));
        f.level[6] = static_cast<float>(0.24 + 0.12 * std::cos(4 * t));
        f.accent[0] = .6f;
    } else if (preset == 1) {
        f.channels = 2; f.mask = 3;
        f.level[ms / 1200 % 2 ? 3 : 7] = .83f;
    } else if (preset == 2) {
        // Standard 7.1 has rear left and right but no rear-center speaker.
        constexpr std::array<size_t, 7> sweep{0, 1, 2, 3, 4, 6, 7};
        f.level[sweep[(ms / 720) % sweep.size()]] = .9f;
    } else if (preset == sideCheckDemo) {
        // Keep both channels audible throughout so the filter itself is
        // responsible for the dark intervals, even at maximum sensitivity.
        f.channels = 2; f.mask = 3;
        const auto step = (ms / 1200) % 4;
        f.level[7] = step == 0 ? .76f : .61f;
        f.level[3] = step == 2 ? .76f : .61f;
    } else {
        f.channels = 2; f.mask = 3;
        f.level[3] = .8f;
        if (ms % 2000 < 500) { f.level[7] = .38f; f.accent[7] = .95f; }
    }
    return f;
}
}
