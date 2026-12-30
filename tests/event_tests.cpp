// Silent, deterministic PCM fixtures. The source channel of each new sound
// is known independently of the analyzer. No playback or device is involved.
#include "analysis.h"
#include "signal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <vector>

using namespace radar;

namespace {
constexpr unsigned rate = 48000, hop = rate / 125;
constexpr unsigned left = 1u << 7, right = 1u << 3;

void check(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "New sounds check failed: %s\n", why);
        std::exit(1);
    }
}

float tone(unsigned sample, unsigned frequency) {
    // Integer periods keep the two test frequencies orthogonal over a hop.
    const unsigned period = rate / frequency;
    return static_cast<float>(std::sin(2 * std::numbers::pi * (sample % period) / period));
}

unsigned directions(const Frame& frame) {
    unsigned bits = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (frame.level[i] > .004f) bits |= 1u << i;
    return bits; // neutral activity occupies slot 8
}

struct Scene {
    audio::Analyzer analyzer;
    audio::CueBuffer worker, shared;
    // Exercise a busy UI handoff without a scheduling race.
    struct Gate {
        bool busy = false;
        bool try_lock() const { return !busy; }
        void unlock() const {}
    } gate;
    Frame source;
    Profile profile;
    Envelope envelope;
    unsigned elapsed = 0;

    explicit Scene(unsigned channels = 2, DWORD mask = 3, int coverage = 0)
        : analyzer(rate, channels, mask) {
        source.channels = static_cast<int>(channels);
        source.mask = mask;
        source.running = true;
        profile.mode = 4;
        profile.coverage = coverage;
        profile.application = false;
    }

    uint64_t clockMs() const { return 1000ull + elapsed * 1000ull / rate; }

    void packet(unsigned frames, auto generate) {
        analyzer.setDetection(profile.detection);
        std::vector<float> pcm(frames * source.channels);
        for (unsigned i = 0; i < frames; ++i)
            generate(elapsed + i, pcm.data() + i * source.channels);
        elapsed += frames;
        audio::Cues current, peaks;
        if (analyzer.consume(reinterpret_cast<const unsigned char*>(pcm.data()), frames,
                             audio::Encoding::F32, sizeof(float), profile.mode, current, peaks))
            worker.append(current, peaks, clockMs());
        worker.tryPublish(gate, shared);
    }

    Frame take(uint64_t now) {
        const auto reading = shared.take(now);
        source.level = reading.level;
        source.accent = reading.accent;
        source.side = reading.side;
        source.discontinuities = shared.discontinuities;
        return envelope.update(source, profile, now);
    }

    Frame draw(unsigned frames, auto generate) {
        packet(frames, generate);
        return take(clockMs());
    }
};

void mixedAudio() {
    for (unsigned bed : {0u, 1u}) {
        for (bool centered : {false, true}) {
            Scene scene;
            auto sound = [=](unsigned t, float* pair) {
                pair[bed] = .25f * tone(t, 250);
                if (t >= rate && t < rate + 4 * hop) {
                    const float hit = (centered ? .4f : .045f) * tone(t, 2000);
                    pair[1 - bed] += hit;
                    if (centered) pair[bed] += hit;
                }
            };
            for (unsigned i = 0; i < rate / hop; ++i) {
                const auto out = scene.draw(hop, sound);
                check(out.events, "event rendering is enabled for stereo");
                if (i >= 100) check(!directions(out), "steady sound settles and stays quiet");
            }
            unsigned seen = 0;
            for (unsigned i = 0; i < 4; ++i) seen |= directions(scene.draw(hop, sound));
            if (centered)
                check(!seen, "equal new sound over a one-sided background stays undirected");
            else
                check(seen == (bed == 0 ? right : left), "quiet new cue wins over a louder steady sound");
        }
    }
}

void afterSilence() {
    for (unsigned side : {0u, 1u}) {
        for (bool centered : {false, true}) {
            Scene scene;
            scene.profile.trail = 0;
            // A loud tone settles on one side. Leave 40 ms of silence, then
            // repeat the same frequency at a much lower level on one or both.
            const auto input = [=](unsigned t, float* pair) {
                if (t < 25 * hop) pair[side] = .4f * tone(t, 2000);
                if (t >= 30 * hop) {
                    pair[side] = .08f * tone(t, 2000);
                    if (centered) pair[1 - side] = pair[side];
                }
            };
            for (int i = 0; i < 30; ++i) scene.draw(hop, input);
            unsigned seen = 0;
            for (int i = 0; i < 3; ++i) seen |= directions(scene.draw(hop, input));
            if (centered)
                check(!seen, "old one-sided tone cannot bias a centered hit after silence");
            else
                check(seen == (side ? right : left), "quieter repeat survives a louder previous tone");
        }
    }
}

void detectionBeforeAggregation() {
    for (int detection : {0, 1, 2}) {
        for (float peak : {.003f, .009f}) {
            // Two opposite onsets within a single 30 Hz draw. The second
            // clears only Sensitive at .003 and Standard or Sensitive at .009.
            const auto input = [=](unsigned t, float* pair) {
                if (t < hop) pair[0] = .3f * tone(t, 2000);
                if (t >= 2 * hop) pair[1] = peak * tone(t, 2000);
            };
            const unsigned expected = detection >= (peak < .005f ? 2 : 1) ? right : left;
            Scene batch;
            batch.profile.detection = detection;
            check(directions(batch.draw(4 * hop, input)) == expected,
                  "a subthreshold hit cannot erase a valid cue within one packet");

            Scene delayed;
            delayed.profile.detection = detection;
            delayed.gate.busy = true;
            delayed.packet(2 * hop, input);
            check(delayed.worker.waiting() && !delayed.shared.waiting(), "first event deferred by busy UI");
            delayed.gate.busy = false;
            check(directions(delayed.draw(2 * hop, input)) == expected,
                  "the same cue wins across a delayed handoff");
        }
    }
}

void oneShot() {
    // In speaker map coverage the raw current level could restart a marker
    // even if the lateral winner was correctly cleared between UI draws.
    Scene scene(8, 0x63f, 1);
    scene.profile.trail = 60;
    auto pulse = [](unsigned t, float* data) { data[6] = .3f * tone(t, 2000); };
    check(directions(scene.draw(hop, pulse)) == left, "isolated marker is visible");
    const auto start = scene.clockMs();
    check(directions(scene.take(start + 16)) == left, "marker survives a draw without new audio");
    check(!directions(scene.take(start + 60)), "cached reading cannot restart a spent marker");

    Scene late;
    late.gate.busy = true;
    late.packet(hop, [](unsigned t, float* data) { data[0] = .3f * tone(t, 2000); });
    late.gate.busy = false;
    late.worker.tryPublish(late.gate, late.shared);
    check(!directions(late.take(late.clockMs() + 70)), "delayed handoff cannot revive an expired onset");
}

void transitions() {
    Scene scene;
    scene.profile.trail = 700;
    auto hit = [](float l, float r) {
        return [=](unsigned t, float* pair) {
            pair[0] = l * tone(t, 2000);
            pair[1] = r * tone(t, 2000);
        };
    };
    check(directions(scene.draw(hop, hit(.1f, 0))) == left, "strong isolated onset appears in one hop");
    check(directions(scene.draw(2 * hop, hit(0, .5f))) == right, "clear reversal replaces the prior marker");
    scene.analyzer.reset();
    scene.worker.discontinuity();
    check(!directions(scene.draw(hop, hit(0, 0))), "a discontinuity clears every previous marker");
    check(!directions(scene.draw(2 * hop, hit(.2f, .18f))), "near-equal stereo cannot choose a side");
}

void routing() {
    auto pulse = [](unsigned channel) {
        return [=](unsigned t, float* data) { data[channel] = .3f * tone(t, 1000); };
    };
    for (int coverage : {0, 1}) {
        Scene mono(1, 4, coverage), unknown(6, 0, coverage), bass(8, 0x63f, coverage);
        check(!directions(mono.draw(2 * hop, pulse(0))), "mono cannot invent a direction");
        check(!directions(unknown.draw(2 * hop, pulse(0))), "unmapped channels cannot invent a direction");
        check(!directions(bass.draw(2 * hop, pulse(3))), "LFE cannot invent a direction");
    }
    Scene activity(2, 3, 2);
    check(!directions(activity.draw(2 * hop, pulse(1))), "activity-only remains undirected");
    // The Windows 7.1 layout is FL, FR, FC, LFE, BL, BR, SL, SR.
    constexpr int positions[]{0, 2, 1, 8, 6, 4, 7, 3};
    for (unsigned channel = 0; channel < 8; ++channel) {
        if (channel == 3) continue;
        Scene map(8, 0x63f, 1);
        check(directions(map.draw(2 * hop, pulse(channel))) == (1u << positions[channel]),
              "a discrete onset reaches its actual 7.1 sector");
    }
}

void cadence(unsigned hz) {
    const unsigned step = rate / hz;
    unsigned correct = 0, wrong = 0, missed = 0, worst = 0;
    for (unsigned side : {0u, 1u}) {
        const unsigned expected = side == 0 ? left : right;
        // Sweep onset phase relative to both the UI and audio hop clocks.
        for (unsigned phase = 0; phase < 48; ++phase) {
            Scene scene;
            const unsigned start = 2 * step + phase * step / 48;
            unsigned first = 0, seen = 0;
            while (scene.elapsed < start + 4 * step) {
                auto out = scene.draw(step, [=](unsigned t, float* pair) {
                    if (t >= start && t < start + 3 * hop)
                        pair[side] = .3f * tone(t - start, 2000);
                });
                const auto visible = directions(out);
                if (scene.elapsed <= start) check(!visible, "marker appeared before onset");
                seen |= visible;
                if (visible && !first) first = scene.elapsed - start;
            }
            if (!seen) ++missed;
            else if (seen != expected) ++wrong;
            else ++correct;
            worst = std::max(first, worst);
        }
    }
    std::printf("Synthetic stereo at %u Hz: %u correct, %u wrong, %u missed. "
                "Worst onset to first scheduled frame %.2f ms (no device or display).\n",
                hz, correct, wrong, missed, 1000. * worst / rate);
    check(correct == 96 && !wrong && !missed, "all isolated onsets reach the expected side");
    check(worst <= step + 2 * hop, "strong onset visible within one analysis window and a draw");
}

// Vary the phase of a short, panned noise burst independently of the
// capture and draw clocks. The background differs between the channels
// and continues changing during every hit, including centered controls.
void backgroundSweep(unsigned hz) {
    const unsigned step=rate/hz;
    unsigned correct=0, wrong=0, missed=0, falseSide=0, ambiguous=0, stray=0;
    constexpr unsigned seeds=480, trials=2*seeds;
    // Keep each background and phase fixed while varying the burst level.
    // Replay each panned case with just a 1.94 dB lead as a second control.
    for (const float amplitude : {.075f, .17f})
    for (const bool close : {false, true})
    for (unsigned trial=0; trial<seeds; ++trial) {
        Scene scene;
        const unsigned direction=trial%3;
        if (close && direction==2) continue;
        const unsigned start=rate/2+(trial*307)%step;
        const float opposite=close ? .8f : .3f;
        unsigned random=0x936fa91u+trial;
        unsigned seen=0;
        const auto generate=[&](unsigned t, float* pair) {
            const double time=double(t)/rate;
            const float bed=static_cast<float>(.032+.009*std::sin(14.*time));
            pair[trial%2]=bed*static_cast<float>(std::sin(2.*std::numbers::pi*223*time));
            pair[1-trial%2]=.45f*bed*static_cast<float>(std::sin(2.*std::numbers::pi*331*time));
            if (t<start || t>=start+6*hop) return;
            random=1664525u*random+1013904223u;
            const float burst=(float(random>>8)/8388608.f-1.f)*amplitude*(1.f-(t-start)/(6.f*hop));
            pair[0]+=direction==1 ? burst*opposite : burst;
            pair[1]+=direction==0 ? burst*opposite : burst;
        };
        while (scene.elapsed<start+6*hop+2*step) {
            const auto mask=directions(scene.draw(step,generate));
            if (scene.elapsed<=start) {
                if (scene.elapsed>=rate/3 && mask) ++stray;
            } else seen|=mask;
        }
        if (close) {
            if (seen) ++ambiguous;
        } else if (direction==2) {
            if (seen) ++falseSide;
        } else if (!seen) ++missed;
        else if (seen==(direction==0?left:right)) ++correct;
        else ++wrong;
    }
    std::printf("Variable background at %u Hz: %u/%u correct, %u missed, %u wrong, "
                "%u/%u centered false sides, %u/%u near-center false sides, %u stray frames.\n",
                hz,correct,trials*2/3,missed,wrong,falseSide,trials/3,ambiguous,trials*2/3,stray);
    std::fflush(stdout);
    check(!wrong && !falseSide && !ambiguous && !stray && correct==trials*2/3, "known bursts over varying stereo levels");
}
} // namespace

int wmain() {
    mixedAudio();
    afterSilence();
    detectionBeforeAggregation();
    oneShot();
    transitions();
    routing();
    cadence(30);
    cadence(60);
    backgroundSweep(30);
    backgroundSweep(60);
    return 0;
}
