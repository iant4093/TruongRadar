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

struct Envelope {
    Frame last;
    uint64_t time = 0;
    Frame update(Frame f, const Profile& p, uint64_t now) {
        if (!f.running) { *this = {}; return f; }
        applyCoverage(f, p.coverage);
        const bool same = last.running && f.channels == last.channels && f.mask == last.mask;
        const float decay = same && p.trail ? float(now - time) / p.trail : 1.f;
        for (size_t i = 0; i != f.level.size(); ++i) {
            f.level[i] = std::clamp(std::max(f.level[i] * p.gain / 100.f, last.level[i] - decay), 0.f, 1.f);
            f.accent[i] = std::clamp(std::max(f.accent[i], last.accent[i] - 1.6f * decay), 0.f, 1.f);
        }
        last = f; time = now;
        return f;
    }
};

// Visual demonstration only. There is no test playback here.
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
        f.level[(ms / 720) % 8] = .9f;
    } else {
        f.channels = 2; f.mask = 3;
        f.level[3] = .8f;
        if (ms % 2000 < 500) { f.level[7] = .38f; f.accent[7] = .95f; }
    }
    return f;
}
}
