// In-memory PCM and simulated clocks only. These fixtures measure the response
// to known stereo mixes, without assuming any correspondence to world positions.
#include "analysis.h"
#include "signal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <numbers>
#include <vector>

namespace {
using namespace radar;
constexpr double tau = 2 * std::numbers::pi;

struct Encounter {
    struct Hit { unsigned start; int side; };
    unsigned rate;
    std::vector<float> pcm;
    std::vector<Hit> labels;

    unsigned at(unsigned ms) const { return rate * ms / 1000; }

    explicit Encounter(unsigned sampleRate) : rate(sampleRate), pcm(2 * at(15000)) {
        // A continuous mechanical drone with slow amplitude modulation.
        for (unsigned i = 0; i < at(15000); ++i) {
            const double t = double(i) / rate;
            const double hum = .009 * std::sin(tau*113*t) + .003 * std::sin(tau*791*t);
            pcm[2*i] = pcm[2*i+1] = static_cast<float>(hum * (1 + .12 * std::sin(tau*.7*t)));
        }
        unsigned seed = 0x826bdf1u;
        auto add = [&](unsigned start, int side, unsigned kind, float gain) {
            // Three different attacks: sharp broadband crack, damped low
            // impact with falling pitch, and a slower rough scrape.
            for (unsigned n = 0; n < at(90); ++n) {
                const double t = double(n) / rate;
                seed = seed * 1664525u + 1013904223u;
                const double noise = double(seed >> 8) / 8388608. - 1.;
                const double impact = std::sin(tau*(270*t - 800*t*t));
                const double x = kind == 0 ? noise * std::exp(-190*t) :
                    kind == 1 ? (impact + .22*noise) * std::exp(-55*t) :
                    noise * std::min(1., 160*t) * std::exp(-38*t);
                const float sample = static_cast<float>(x * gain);
                pcm[2*(start+n)]   += side > 0 ? .16f*sample : sample;
                pcm[2*(start+n)+1] += side < 0 ? .16f*sample : sample;
            }
        };
        for (unsigned i = 0; i < 18; ++i) {
            const Hit event{at(503 + 471*i + (37*i)%61), int(i%3)-1};
            labels.push_back(event);
            add(event.start, event.side, i/3%3, i < 9 ? .31f : .16f);
        }
        // Rapid pairs from opposite sides, occasionally mixed with a
        // simultaneous centered impact. No single correct side is assumed.
        for (unsigned i = 0; i < 32; ++i) {
            const auto start = at(9500 + 127*i);
            const int side = i%2 ? 1 : -1;
            add(start, side, i%3, .21f);
            add(start + at(9 + (23*i)%48), -side, (i+1)%3, .14f);
            if (i%3 == 0) add(start, 0, 1, .12f);
        }
    }
};

void replay(const Encounter& mix, unsigned hz) {
    auto require = [&](bool ok, unsigned sample, const char* reason) {
        if (!ok) {
            std::fprintf(stderr, "Synthetic encounter at %u Hz audio, %u Hz draw, %.2f ms: %s\n",
                         mix.rate, hz, 1000.*sample/mix.rate, reason);
            std::exit(1);
        }
    };
    audio::Analyzer analyzer(mix.rate, 2, 3);
    Profile profile;
    profile.mode = 4;
    analyzer.setDetection(profile.detection);
    Envelope envelope;
    audio::CueBuffer worker, shared;
    std::mutex gate;
    // Variable packet lengths are independent of both the 8 ms analysis hop
    // and the display clock. A draw only sees completely delivered packets.
    constexpr unsigned packets[]{3, 11, 7, 9, 5, 12, 6, 10};
    unsigned packetIndex = 0, packetStart = 0, packetEndMs = packets[0];
    unsigned hits = 0, centered = 0, crowded = 0, lit = 0, switches = 0;
    int previous = 0;
    std::vector<unsigned> first(mix.labels.size());
    for (unsigned draw = 1; draw <= 15*hz; ++draw) {
        const unsigned sample = draw * mix.rate / hz;
        while (mix.at(packetEndMs) <= sample) {
            const auto end = mix.at(packetEndMs);
            audio::Cues current, peaks;
            if (analyzer.consume(reinterpret_cast<const unsigned char*>(mix.pcm.data()+2*packetStart),
                                 end-packetStart, audio::Encoding::F32, sizeof(float), 4, current, peaks))
                worker.append(current, peaks, 1000 + packetEndMs);
            worker.tryPublish(gate, shared);
            packetStart = end;
            packetEndMs += packets[++packetIndex % std::size(packets)];
        }
        const auto now = 1000 + draw*1000/hz;
        const auto cues = shared.take(now);
        Frame frame;
        frame.running = true;
        frame.channels = 2;
        frame.mask = 3;
        frame.level = cues.level;
        frame.accent = cues.accent;
        frame.side = cues.side;
        const auto out = envelope.update(frame, profile, now);
        int visible = 0;
        for (unsigned i = 0; i < out.level.size(); ++i) {
            const float v = out.level[i];
            require(v >= 0 && v <= 1, sample, "invalid strength");
            if (v <= .004f) continue;
            require(!visible && (i == 7 || i == 3), sample, "stereo must show at most one lateral marker");
            visible = i == 7 ? -1 : 1;
        }
        if (sample >= mix.at(9500) && sample < mix.at(13800)) {
            ++crowded;
            if (visible) ++lit;
            if (visible && previous && visible != previous) ++switches;
            previous = visible;
            continue;
        }
        if (!visible || sample < mix.at(350)) continue;
        bool assigned = false;
        for (size_t i = 0; i < mix.labels.size(); ++i) {
            const auto& hit = mix.labels[i];
            if (sample < hit.start || sample >= hit.start + mix.at(350)) continue;
            require(hit.side == visible, sample, "wrong side or directional cue on a centered impact");
            if (!first[i]) first[i] = sample - hit.start;
            assigned = true;
        }
        require(assigned, sample, "unexplained cue over settled ambience");
    }
    for (size_t i = 0; i < first.size(); ++i) {
        if (!mix.labels[i].side) { ++centered; continue; }
        require(first[i] && first[i] <= mix.at(75), mix.labels[i].start, "missed or late isolated attack");
        ++hits;
    }
    const auto worst = *std::max_element(first.begin(), first.end());
    std::printf("Synthetic encounter %u Hz audio, %u Hz draw: %u directed hits, %u centered controls, "
                "%.2f ms worst scheduled onset-to-marker. Unscored overlaps: %u/%u lit draws, "
                "%u direct switches.\n", mix.rate, hz, hits, centered,
                1000.*worst/mix.rate, lit, crowded, switches);
}
} // namespace

int wmain() {
    for (unsigned rate : {44100u, 48000u, 96000u}) {
        const Encounter mix(rate);
        replay(mix, 30);
        replay(mix, 60);
    }
    return 0;
}
