#include "analysis.h"
#include "audio.h"
#include "check.h"
#include "outputwatch.h"
#include "signal.h"

#include <audioclient.h>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>

using namespace radar;
using namespace radar::audio;

namespace {
void check(bool condition, const char* reason) {
    if (!condition) {
        std::fprintf(stderr, "Audio check failed: %s\n", reason);
        std::exit(1);
    }
}

void sampleFormats() {
    unsigned char data[]{0x00, 0x00, 0x00, 0x80};
    check(readSample(data, Encoding::U8) == -1.f, "unsigned 8-bit PCM");
    check(readSample(data + 2, Encoding::S16) == -1.f, "16-bit PCM");
    check(readSample(data + 1, Encoding::S24) == -1.f, "packed 24-bit PCM");
    check(readSample(data, Encoding::S32) == -1.f, "32-bit PCM");
    data[3] = 0x40;
    check(readSample(data + 1, Encoding::S24) == .5f, "positive 24-bit PCM");
    float input = std::numeric_limits<float>::quiet_NaN();
    check(readSample(reinterpret_cast<unsigned char*>(&input), Encoding::F32) == 0.f, "invalid float");
    input = 1.9f;
    check(readSample(reinterpret_cast<unsigned char*>(&input), Encoding::F32) == 1.f, "clipping");
    const double value = -.375;
    check(readSample(reinterpret_cast<const unsigned char*>(&value), Encoding::F64) == -.375f, "64-bit float");
}

void packetEquivalence(unsigned rate, unsigned channels, uint32_t mask, Encoding type, unsigned stride) {
    Analyzer scalar(rate, channels, mask), packet(rate, channels, mask);
    Cues reference, current;
    const unsigned hop = (rate + 62) / 125;
    const unsigned lengths[]{1, hop - 1, 0, hop / 3, hop + 1, 2 * hop + 9};
    uint32_t state = 77;
    for (unsigned p = 0; p < 48; ++p) {
        if (p == 37) {
            scalar.reset();
            packet.reset();
        }
        const bool silent = p == 0 || (p >= 10 && p < 27);
        const int mode = (p / 3) % 5;
        const unsigned frames = lengths[p % 6];
        // Deliberately unaligned input with no padding after the last lane.
        std::vector<unsigned char> buffer(1 + frames * channels * stride);
        unsigned char* data = buffer.data() + 1;
        for (unsigned i = 0; i < frames * channels; ++i) {
            state = state * 1664525u + 1013904223u;
            const int noise = static_cast<int>(state >> 16) - 32768;
            float x = static_cast<float>(noise) / (p % 4 ? 65536.f : 16777216.f);
            if (p % 4 && i % 127 == 0) x = 1.7f;
            if (i % 257 == 0) x = std::numeric_limits<float>::infinity();
            if (i % 181 == 0) x = std::numeric_limits<float>::quiet_NaN();
            auto* dest = data + i * stride;
            if (type == Encoding::F32) std::memcpy(dest, &x, sizeof x);
            else if (type == Encoding::F64) {
                const double d = x;
                std::memcpy(dest, &d, sizeof d);
            } else std::memcpy(dest, &state, stride);
        }
        Cues expectedPeaks, peaks;
        bool expected = false;
        float sample[32]{};
        for (unsigned f = 0; f < frames; ++f) {
            if (!silent) {
                for (unsigned c = 0; c < channels; ++c)
                    sample[c] = readSample(data + (f * channels + c) * stride, type);
            }
            if (scalar.push(sample, mode, reference)) {
                expectedPeaks.include(reference);
                expected = true;
            }
        }
        const bool emitted = packet.consume(silent ? nullptr : data, frames, type, stride, mode, current, peaks);
        check(emitted == expected, "packet changed analysis timing");
        check(reference.level == current.level && reference.accent == current.accent, "packet changed cue");
        check(reference.side == current.side && expectedPeaks.side == peaks.side, "packet changed side decision");
        check(expectedPeaks.level == peaks.level && expectedPeaks.accent == peaks.accent, "packet changed peak");
    }
}

void stalledReader() {
    // Force exactly the desired lock outcomes without scheduling races.
    struct Gate {
        bool busy = true;
        bool try_lock() const { return !busy; }
        void unlock() const {}
    } gate;
    CueBuffer worker, shared;
    Cues left, right;
    left.level[7] = .7f;
    left.accent[7] = .9f;
    right.level[3] = .5f;
    worker.append({}, left, 100);
    worker.tryPublish(gate, shared);
    check(worker.waiting() && !shared.take(100).active(), "busy reader retains worker peak");
    worker.append(right, right, 110);
    gate.busy = false;
    worker.tryPublish(gate, shared);
    const auto both = shared.take(116);
    check(!worker.waiting() && both.level[3] == .5f && both.level[7] == .7f && both.accent[7] == .9f,
          "latest cue and brief contended peak delivered together");
    check(shared.take(120).level == right.level, "previous peak consumed once");

    gate.busy = true;
    worker.append({}, left, 130);
    worker.tryPublish(gate, shared);
    gate.busy = false;
    worker.tryPublish(gate, shared); // idle retry, no new audio
    check(shared.take(155).level == left.level && !shared.take(156).active(), "idle retry once");
    worker.append(left, left, 200);
    worker.tryPublish(gate, shared);
    check(!shared.take(281).active() && shared.audible == 200, "late delivery never refreshes stale audio");

    worker.append(left, left, 300);
    worker.tryPublish(gate, shared);
    gate.busy = true;
    worker.append({}, left, 305);
    worker.discontinuity();
    worker.tryPublish(gate, shared);
    worker.append(right, right, 310);
    gate.busy = false;
    worker.tryPublish(gate, shared);
    check(shared.discontinuities == 1 && shared.take(311).level == right.level,
          "stream break clears old shared and deferred cues");

    worker.append({}, left, 400);
    worker.tryPublish(gate, shared);
    worker.append({}, right, 470);
    worker.tryPublish(gate, shared);
    check(shared.take(490).level == right.level && !shared.take(491).active(),
          "an expired batch must not hide a newer one-shot tail");

    // Fill past capacity while the reader is busy, then drain into a
    // second full buffer. Both sides arriving at the same tick must survive.
    for (uint64_t t = 500; t < 700; ++t) shared.append({}, left, t);
    for (uint64_t t = 700; t <= 900; ++t) worker.append({}, t == 820 ? right : Cues{}, t);
    worker.append({}, left, 900);
    worker.tryPublish(gate, shared);
    check(shared.take(900).level == both.level && !shared.take(901).active(),
          "ring wrap preserves the inclusive freshness window");

    worker.append(left, left, 902);
    shared.discontinuity();
    shared.revision = 8;
    worker.tryPublish(gate, shared);
    check(!worker.waiting() && !shared.take(903).active() && !shared.audible,
          "a delayed reading from an earlier response cannot relight either side");
    worker.revision = shared.revision;
    worker.append(right, right, 904);
    worker.tryPublish(gate, shared);
    check(shared.take(905).level == right.level, "the new response can publish immediately");
}

void idleTail() {
    for (int mode : {0, 1, 2, 3, 4}) {
        Analyzer a(48000, 2, 3);
        Cues current, peaks, tail;
        float samples[480 * 2]{};
        const auto* packet = reinterpret_cast<const unsigned char*>(samples);
        for (int i = 384; i < 480; ++i) samples[2 * i + 1] = .5f;
        check(a.consume(packet, 480, Encoding::F32, 4, mode, current, peaks) && !peaks.active(),
              "first complete hop excludes the final 96 frames");
        auto uninterrupted = a;
        check(a.hasTail() && a.takeTail(mode, tail) && tail.level[3] > .7f && !tail.level[7],
              "isolated final impulse survives endpoint idle");
        if (mode == 3) check(tail.side.index == 3, "clear isolated tail needs no extra packet");
        check(!a.hasTail() && !a.takeTail(mode, tail) && !tail.active(), "idle cannot replay a tail");
        Cues next, nextPeaks;
        check(a.consume(nullptr, 288, Encoding::F32, 4, mode, current, peaks) &&
              uninterrupted.consume(nullptr, 288, Encoding::F32, 4, mode, next, nextPeaks) &&
              current.level == next.level && current.accent == next.accent && current.side == next.side && !a.hasTail(),
              "idle probe leaves subsequent hop timing and filter state untouched");

        a.reset();
        for (int i = 0; i < 384; ++i) samples[2 * i] = .5f;
        a.consume(packet, 480, Encoding::F32, 4, mode, current, peaks);
        check(current.level[7] > 0 && a.takeTail(mode, tail) && !tail.level[7] && tail.level[3] > 0,
              "a new side in the tail does not prolong the previous side");
        a.reset();
        a.consume(packet, 384, Encoding::F32, 4, mode, current, peaks);
        a.consume(nullptr, 96, Encoding::F32, 4, mode, current, peaks);
        check(!a.takeTail(mode, tail) && !tail.active(), "silent tail never repeats an earlier hop");
        a.reset();
        check(!a.consume(packet, 48, Encoding::F32, 4, mode, current, peaks) && a.takeTail(mode, tail),
              "packet shorter than a single hop");
        a.consume(nullptr, 48, Encoding::F32, 4, mode, current, peaks);
        check(!a.takeTail(mode, tail), "short silent extension of the same hop cannot replay a peak");
        a.consume(packet + 384 * 2 * sizeof(float), 48, Encoding::F32, 4, mode, current, peaks);
        check(a.takeTail(mode, tail) && !tail.level[7] && tail.level[3] > 0,
              "another short packet in the same hop can add a new side");
        a.reset();
        check(!a.takeTail(mode, tail), "discontinuity removes any tail");
    }
}

void packetGap() {
    // A 10 ms packet ends with a strong left impulse after the first 8 ms
    // hop. A quieter right-only packet starts after a 60 ms hole in audio.
    constexpr uint64_t start = 10000000, next = start + 100000;
    for (unsigned channels : {2u, 6u, 8u}) {
        const unsigned mask = channels == 2 ? 3 : channels == 6 ? 0x3f : 0x63f;
        const int left = channels == 2 ? 7 : 0, right = channels == 2 ? 3 : 2;
        std::vector<float> first(480 * channels), second(480 * channels);
        for (unsigned i = 384; i < 480; ++i) first[i * channels] = .5f;
        for (unsigned i = 0; i < 480; ++i) second[i * channels + 1] = .05f;
        const auto* a = reinterpret_cast<const unsigned char*>(first.data());
        const auto* b = reinterpret_cast<const unsigned char*>(second.data());
        Analyzer analyzer(48000, channels, mask);
        Cues current, peaks, tail;
        check(!analyzer.beginPacket(start, 480, 0, tail), "first packet has no previous tail");
        analyzer.consume(a, 480, Encoding::F32, 4, 0, current, peaks);
        auto pending = analyzer;
        check(analyzer.takeTail(0, tail) && tail.level[left] > .7f, "left tail reported during idle");
        check(!analyzer.beginPacket(next + 600000, 480, 0, tail), "resume never reissues the tail");
        analyzer.consume(b, 480, Encoding::F32, 4, 0, current, peaks);
        check(!peaks.level[left] && !peaks.accent[left] && peaks.level[right] > .5f,
              "sample-time gap cannot make the previous side dominate a new sound");
        // The next packet can arrive before the idle timer runs. Preserve its
        // predecessor's unheard tail separately, at the original packet time.
        auto delayed = pending;
        check(pending.beginPacket(next + 160000, 480, 0, tail) && tail.level[left] > .7f,
              "gap keeps an unreported impulse");
        for (const uint64_t stamp : {next, uint64_t{0}}) {
            auto contiguous = delayed;
            check(!contiguous.beginPacket(stamp, 480, 0, tail), "no invented gap");
            peaks = {};
            contiguous.consume(b, 480, Encoding::F32, 4, 0, current, peaks);
            check(peaks.level[left] > .7f && peaks.level[right] > .5f,
                  "late contiguous or untimestamped audio retains overlapping sounds");
        }
    }
}

void layout(unsigned rate, uint32_t mask, std::initializer_list<int> expected) {
    const unsigned count = static_cast<unsigned>(expected.size());
    unsigned channel = 0;
    for (const int position : expected) {
        Analyzer analyzer(rate, count, mask);
        Cues out;
        float data[32]{};
        data[channel++] = .1f;
        for (unsigned i = 0; i < rate / 40; ++i) analyzer.push(data, 0, out);
        for (int i = 0; i < 9; ++i) {
            if (i == position) check(std::abs(out.level[i] - (52.f / 72.f)) < .001f, "speaker level");
            else check(!out.level[i] && !out.accent[i], "invented direction");
        }
        analyzer.reset();
        float silence[32]{};
        for (unsigned i = 0; i < rate / 100; ++i) analyzer.push(silence, 0, out);
        for (size_t i = 0; i < 9; ++i)
            check(!out.level[i] && !out.accent[i], "stale cue after discontinuity");
    }
}

void dynamics() {
    Analyzer analyzer(48000, 2, 3);
    Cues out;
    auto run = [&](float left, float right, int ms, int mode = 0) {
        const float samples[]{left, right};
        for (int i = 0; i < 48 * ms; ++i) analyzer.push(samples, mode, out);
    };
    run(.00001f, 0, 32);
    check(!out.level[7] && !out.accent[7], "noise floor");
    run(.1f, .1f, 200);
    check(out.level[3] == out.level[7] && out.level[3] > 0 && !out.level[8], "centered stereo");
    run(0, .5f, 1000);
    check(!out.level[7] && out.level[3] > .8f && out.accent[3] < .05f, "steady foreground");
    run(.01f, .5f, 16);
    check(out.accent[7] > .7f && out.accent[3] < .05f, "quiet onset during a louder sound");
    check(out.level[7] > .4f && out.level[7] < out.level[3], "shared reference");
    run(.01f, .5f, 1000, 1);
    check(out.level[3] < .15f, "quiet preset reduces sustained sounds");
    run(1.f, 0, 16, 2);
    check(!out.level[3] && !out.accent[7] && out.level[7] > .99f, "continuous and rapid reversal");
    Cues betweenDraws;
    betweenDraws.include(out);
    run(0, 0, 32);
    betweenDraws.include(out);
    check(!out.level[7] && betweenDraws.level[7] > .99f, "short peak retention");
}

// Exercise the real hop, packet maxima, worker handoff and UI envelope without
// a device. Each packet spans two 8 ms hops, so its first hop may straddle a
// change of direction and the second contains only the new input.
struct ClearSideInput {
    Analyzer analyzer;
    CueBuffer worker, shared;
    Cues current;
    std::mutex lock;
    Frame input;
    Profile profile;
    Envelope envelope;

    explicit ClearSideInput(unsigned channels = 2, DWORD mask = 3) : analyzer(48000, channels, mask) {
        input.running = true;
        input.channels = static_cast<int>(channels);
        input.mask = mask;
        profile.mode = 3;
        profile.trail = 700;
    }

    void append(uint64_t time, std::initializer_list<float> samples) {
        check(samples.size() == static_cast<size_t>(input.channels), "Clear side fixture channel count");
        std::vector<float> packet(768 * samples.size());
        for (size_t i = 0; i < packet.size(); i += samples.size())
            std::copy(samples.begin(), samples.end(), packet.data() + i);
        Cues peaks;
        check(analyzer.consume(reinterpret_cast<const unsigned char*>(packet.data()), 768,
              Encoding::F32, sizeof(float), profile.mode, current, peaks), "Clear side analysis hop");
        worker.append(current, peaks, time);
    }

    Frame take(uint64_t time) {
        worker.tryPublish(lock, shared);
        const auto cues = shared.take(time);
        input.level = cues.level;
        input.accent = cues.accent;
        input.side = cues.side;
        input.discontinuities = shared.discontinuities;
        return envelope.update(input, profile, time);
    }

    Frame draw(uint64_t time, std::initializer_list<float> samples) {
        append(time, samples);
        return take(time);
    }
};

void clearSideStability() {
    SideHistory history;
    const auto decide = [&](float leadDb) {
        std::array<float, 9> levels{};
        levels[7] = .6f + leadDb / 72.f;
        levels[3] = .6f;
        return clearSide(levels, {}, &history).index;
    };
    for (int n = 0; n < 125; ++n) {
        check(decide(4.5f) == 0 && decide(0) == 0, "centered audio cancels a tentative side");
        check(decide(-5.f) == 0 && decide(5.f) == 0 && decide(-5.f) == 0 && decide(0) == 0,
              "alternating marginal readings never confirm each other");
    }
    check(decide(4.5f) == 0 && decide(4.5f) == 7 && decide(3.2f) == 7,
          "a sustained marginal lead starts on the second hop and holds at 3 dB");
    check(decide(-6.1f) == 3 && decide(6.1f) == 7, "clear reversals need no confirmation");
    check(decide(-5.9f) == 0 && decide(-5.9f) == 3, "a marginal reversal clears the old winner first");
    check(decide(0) == 0 && decide(5.f) == 0 && decide(3.5f) == 0 && decide(5.f) == 0,
          "an unconfirmed lead cannot use the hold threshold");
    check(clearSide({}, {}, &history).index == -1 && decide(5.f) == 0, "silence clears a pending cue");

    for (unsigned rate : {44100u, 48000u, 96000u}) {
        Analyzer analyzer(rate, 2, 3);
        Cues reading;
        const auto hop = [&](float left, float right) {
            const float pair[]{left, right};
            for (unsigned i = 0; i < (rate + 62) / 125; ++i)
                if (analyzer.push(pair, 3, reading)) return reading.side.index;
            return -2;
        };
        check(hop(.17f, .1f) == 0, "first 8 ms near the threshold stays dark");
        analyzer.reset();
        check(hop(.17f, .1f) == 0 && hop(.17f, .1f) == 7, "a reset cannot confirm the previous lead");
        analyzer.reset();
        check(hop(.1f, .22f) == 3, "a distinct first sound appears within one hop");
    }
}

void clearSidePipeline() {
    const auto only = [](const Frame& f, int side) {
        const int opposite = side == 7 ? 3 : 7;
        return f.level[side] > .004f && !f.level[opposite] && !f.accent[opposite];
    };
    const auto neither = [](const Frame& f) {
        return !f.level[7] && !f.level[3] && !f.accent[7] && !f.accent[3];
    };
    {
        ClearSideInput in;
        check(neither(in.draw(100, {.157f, .1f})), "3.92 dB cannot start Clear side");
        in.analyzer.reset();
        check(only(in.draw(116, {.16f, .1f}), 7), "4.08 dB starts Clear side after two hops");
        check(only(in.draw(132, {.142f, .1f}), 7), "3.05 dB holds an established lead");
        in.draw(148, {.14f, .1f}); // allow one mixed window on release
        check(neither(in.draw(164, {.14f, .1f})), "2.92 dB releases despite a long trail");
        check(neither(in.draw(180, {.15f, .1f})), "released lead needs a new attack");
    }
    {
        ClearSideInput in;
        in.profile.gain = 250;
        check(neither(in.draw(100, {.0018f, 0})), "gain cannot lift hiss past the -54 dBFS gate");
        check(only(in.draw(116, {.0022f, 0}), 7), "signal above the floor can light a side");
        check(only(in.draw(132, {.7f, .3f}), 7), "decide before gain clips both sides");
        check(only(in.draw(148, {.1f, .4f}), 3), "reversal immediately clears old level and accent");
        in.draw(164, {0, 0});
        in.draw(180, {0, 0});
        check(neither(in.draw(228, {0, 0})), "Clear side silence fades within 60 ms of the final peak");
    }
    {
        ClearSideInput in;
        in.append(100, {.9f, .1f});
        in.append(100, {.01f, .2f});
        check(only(in.take(100), 3), "same-tick L to R uses the newest lead, not the louder old peak");
        in.append(116, {.3f, .01f});
        in.append(132, {.3f, .3f});
        check(only(in.take(133), 7), "one draw retains a brief clear side before a tie");
        check(neither(in.draw(149, {.3f, .3f})), "continued tie clears both edges on the next draw");
    }
    {
        ClearSideInput in(2, 0x600);
        check(only(in.draw(100, {.01f, .4f}), 3), "side-pair stereo reports the right winner");
        check(neither(in.take(164)), "cached levels cannot restart a spent Clear side fade");
    }
    {
        ClearSideInput in;
        in.profile.coverage = 2;
        const auto activity = in.draw(100, {.2f, .01f});
        check(neither(activity) && activity.level[8] > 0, "Activity only stays undirected");
    }
    {
        ClearSideInput in(1, 4);
        const auto mono = in.draw(100, {.2f});
        check(neither(mono) && mono.level[8] > 0, "Clear side never invents a mono direction");
    }
    {
        ClearSideInput in(8, 0x63f);
        in.profile.coverage = 1;
        const auto map = in.draw(100, {.2f, .1f, 0, .1f, .3f, 0, .4f, .1f});
        check(map.level[0] && map.level[2] && map.level[8] && map.level[6] && map.level[7] && map.level[3],
              "Clear side preserves simultaneous discrete speakers and neutral bass");
    }
}

void routeCheck(unsigned rate, DWORD mask) {
    using namespace channelCheck;
    const unsigned channels = static_cast<unsigned>(std::popcount(mask));
    Frame source;
    source.channels = static_cast<int>(channels);
    source.mask = mask;
    check(checkableLayout(source), "usable route admitted to the channel check");
    const unsigned frames = rate / 5;
    const unsigned steps = channels > 2 ? channels + 4 : channels;
    std::vector<float> buffer(frames * channels);
    for (unsigned step = 0; step < steps; ++step) {
        const bool control = step >= channels;
        const unsigned c = control ? step - channels : step;
        const int input = control && c >= 2 ? 1 - static_cast<int>(c) : static_cast<int>(c);
        const unsigned width = control ? 2 : channels;
        makePulse(buffer.data(), rate, width, control ? 3 : mask, input);
        Analyzer analyzer(rate, channels, mask);
        Cues current, peaks;
        for (unsigned f = 0; f < frames; ++f) {
            float samples[8]{};
            for (unsigned j = 0; j < width; ++j) {
                const auto x = buffer[f * width + j];
                check(std::abs(x) <= .0158f, "pulse amplitude");
                if (f == 0 || f == frames - 1) check(x == 0.f, "pulse taper");
                samples[j] = x; // Ideal stereo delivery occupies FL/FR on a surround route.
            }
            if (analyzer.push(samples, 2, current)) peaks.include(current);
        }
        const int expected = sector(channels, mask, c);
        const bool both = control && c >= 2;
        check(score(peaks.level, expected, control, both) == Verdict::Passed, "clean probe");
        check(score({}, expected, control, both) == Verdict::Weak, "silent probe");
        if (control) {
            peaks.level[4] = .4f;
            check(score(peaks.level, expected, true, both) == Verdict::SurroundFromStereo,
                  "stereo upmix detected");
            peaks.level[4] = .18f;
            check(score(peaks.level, expected, true, both) == Verdict::SurroundFromStereo,
                  "quiet rear activity from a stereo control must not pass");
        } else {
            const int other = (expected + 1) % 9;
            peaks.level[other] = peaks.level[expected];
            check(score(peaks.level, expected, false, false) == Verdict::OtherChannels, "duplicate");
            peaks.level[expected] = 0;
            check(score(peaks.level, expected, false, false) == Verdict::Weak, "channel swap");
        }
    }
}

Frame waitForStart(Capture& capture) {
    Frame result;
    for (int i = 0; i < 350; ++i) {
        result = capture.frame();
        if (result.running || result.failed) break;
        Sleep(20);
    }
    return result;
}

ULONGLONG created(HANDLE process) {
    FILETIME start{}, end{}, kernel{}, user{};
    check(GetProcessTimes(process, &start, &end, &kernel, &user) != FALSE, "process identity");
    return (static_cast<ULONGLONG>(start.dwHighDateTime) << 32) | start.dwLowDateTime;
}

void packetFreshness() {
    // All packets finish delivery at the same UI tick, but their audio was
    // produced at different times. Expiry must include the delivery delay.
    constexpr ULONGLONG now = 100000000;
    const PacketClock queued{now - 1100000, now, 2000, 48000};
    check(queued.at(480) == 1900, "a queued 10 ms packet retains its 100 ms age");
    check(PacketClock{now - 400000, now, 2000, 44100}.at(441) == 1970,
          "packet age accounts for the source sample rate");
    check(PacketClock{0, now, 2000, 48000}.at(480) == 2000 &&
          PacketClock{now + 1, now, 2000, 48000}.at(480) == 2000 &&
          PacketClock{now - 1000, now, 2000, 48000}.at(480) == 2000,
          "missing or future sample times cannot advance the queue clock");
    check(PacketClock{now - 1100000, now, 10, 48000}.at(480) == 0,
          "negative tick estimates saturate rather than wrapping");
    Cues left, right;
    left.level[7] = .9f;
    right.level[3] = .4f;
    left.events = right.events = true;
    CueBuffer buffer;
    buffer.append(left, left, queued.at(480));
    check(!buffer.take(2000).active(), "late delivery cannot relight a stale onset");
    buffer.append({}, left, queued.at(480));
    check(!buffer.take(2000).active(), "an idle tail carries the packet's original sample time");
    buffer.append(left, left, queued.at(384));
    buffer.append(right, right, queued.at(4608));
    check(buffer.take(2000).level == right.level, "old and fresh cues within one long packet expire independently");
    const PacketClock boundary{now - 600000, now, 2000, 48000};
    buffer.append(left, left, boundary.at(480));
    check(buffer.take(2000).active(), "the final 50 ms onset tick is inclusive");
    buffer.append(left, left, boundary.at(480));
    check(!buffer.take(2001).active(), "an onset expires after 50 ms including the queue delay");
    left.events = false;
    buffer.append(left, left, boundary.at(480));
    check(buffer.take(2030).active() && !buffer.take(2031).active(), "continuous readings expire after 80 ms");
}

void recoveryPolicy() {
    for (const bool app : {true, false}) {
        check(reconnectDelay(AUDCLNT_E_DEVICE_INVALIDATED, app) == 150 &&
              reconnectDelay(AUDCLNT_E_RESOURCES_INVALIDATED, app) == 150,
              "endpoint invalidation prompts quick recovery");
        check(reconnectDelay(AUDCLNT_E_SERVICE_NOT_RUNNING, app) == 1500 &&
              reconnectDelay(RPC_E_DISCONNECTED, app) == 1500 &&
              reconnectDelay(HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE), app) == 1500,
              "audio service loss permits a bounded retry rate for the same source");
        check(!reconnectDelay(E_ACCESSDENIED, app) &&
              !reconnectDelay(AUDCLNT_E_UNSUPPORTED_FORMAT, app) &&
              !reconnectDelay(AUDCLNT_E_WRONG_ENDPOINT_TYPE, app), "invalid sources remain terminal");
    }
    check(!reconnectDelay(E_ABORT, true) && !reconnectDelay(E_INVALIDARG, true) &&
          !reconnectDelay(E_FAIL, true), "other app activation errors fail closed");
    check(reconnectDelay(HRESULT_FROM_WIN32(ERROR_NOT_FOUND), false) == 1500,
          "a missing pinned output waits for the same device");
}

void outputNotifications() {
    // Exercise the production callback directly, without changing a device
    // or subscribing to any actual audio events.
    for (bool followDefault : {false, true}) {
        auto watch = Microsoft::WRL::Make<OutputChange>(std::wstring(followDefault ? L"" : L"Headset"));
        check(watch && watch->changed, "create endpoint change callback");
        const auto signaled = [&] { return WaitForSingleObject(watch->changed.get(), 0) == WAIT_OBJECT_0; };
        watch->OnDefaultDeviceChanged(eRender, eConsole, L"Speakers");
        check(signaled() == followDefault, "default switches during setup affect only unpinned capture");
        if (followDefault) {
            watch->OnDeviceRemoved(L"Other");
            check(!signaled() && !watch->bindDefault(nullptr) && !watch->bindDefault(L""),
                  "a default subscription requires a real playback device ID");
            check(watch->bindDefault(L"Headset"), "bind the actual default endpoint");
        }
        check(!watch->bindDefault(L"Other"), "a published endpoint ID is immutable");
        watch->OnDefaultDeviceChanged(eCapture, eConsole, L"Microphone");
        watch->OnDefaultDeviceChanged(eRender, eCommunications, L"Other");
        watch->OnPropertyValueChanged(L"Other", PKEY_AudioEngine_DeviceFormat);
        watch->OnPropertyValueChanged(L"Headset", PKEY_Device_FriendlyName);
        watch->OnDeviceStateChanged(L"Other", DEVICE_STATE_DISABLED);
        watch->OnDeviceStateChanged(L"Headset", DEVICE_STATE_ACTIVE);
        watch->OnDeviceRemoved(nullptr);
        check(!signaled(), "unrelated audio events do not restart capture");
        watch->OnPropertyValueChanged(L"HEADSET", PKEY_AudioEngine_DeviceFormat);
        check(signaled(), "mix format changes reopen the active endpoint");
        watch->OnPropertyValueChanged(L"Headset", PKEY_AudioEndpoint_PhysicalSpeakers);
        check(signaled(), "speaker map changes reopen the active endpoint");
        watch->OnDeviceStateChanged(L"Headset", DEVICE_STATE_UNPLUGGED);
        check(signaled(), "unplugged active output invalidates capture");
        watch->OnDeviceRemoved(L"Headset");
        check(signaled(), "removed active output invalidates capture");
        watch->OnDefaultDeviceChanged(eRender, eConsole, nullptr);
        check(signaled() == followDefault, "default removal is still observed after binding");
    }
}

void responseRevisions() {
    Capture capture;
    const auto expect = [&](int mode, uint64_t count) {
        capture.setMode(mode);
        const auto f = capture.frame();
        check(!f.running && f.discontinuities == count, "response change invalidates earlier cues exactly once");
    };
    expect(0, 0);
    expect(4, 1); expect(4, 1);
    expect(3, 2); expect(4, 3);
    expect(0, 4); expect(4, 5);
    expect(5, 5); expect(-1, 6);
    capture.setMode(4,2);
    check(capture.frame().discontinuities==7, "enable sensitive detection");
    capture.setMode(4,0);
    check(capture.frame().discontinuities==8, "changing detection clears older readings");
    capture.setMode(4,0);
    check(capture.frame().discontinuities==8, "unchanged detection keeps current readings");
}

void appMatching() {
    const App original{41, L"Game.exe", 101, L"C:\\Games\\Trò chơi\\Game.exe"};
    const App other{42, L"Game.exe", 102, L"D:\\Games\\Trò chơi\\Game.exe"};
    const App restarted{43, L"New display name", 103, L"c:\\Games\\Trò chơi\\GAME.exe"};
    const App legacy{44, L"Game.exe", 104};
    const App duplicate{45, L"Game.exe", 105, original.identity};
    const App incomplete{46, L"Game.exe", 0, original.identity};
    const std::vector<App> choices{other, restarted, legacy};
    const auto match = matchApp(original.identity, choices);
    check(match && match->pid == restarted.pid && match->created == restarted.created,
          "manual reselect uses fresh PID and creation time");
    check(matchApp(L"c:/Games/Trò chơi/Game.exe", choices).has_value(), "Windows path normalization");
    check(!matchApp(original.identity, {other, legacy}), "same executable name at another location");
    check(!matchApp(original.name, choices) && !matchApp(legacy.identity, choices), "legacy profile");
    check(!matchApp(original.identity, {}), "no audio sessions");
    check(!matchApp(original.identity, {duplicate, original}), "ambiguous executable");
    check(!matchApp(original.identity, {duplicate, restarted}), "case-insensitive ambiguity");
    check(!matchApp(original.identity, {incomplete}), "missing process creation time");
    check(!matchApp(original.identity + L'\0' + L"other", choices), "embedded NUL");
}

void appSnapshot(const std::vector<App>& choices) {
    for (const auto& app : choices) {
        check(app.pid && app.created && !app.identity.empty(), "picker identity");
        check(app.name.find_first_of(L"\\/") == std::wstring::npos, "display name omits path");
        const auto count = std::count_if(choices.begin(), choices.end(), [&](const App& other) {
            return CompareStringOrdinal(app.identity.c_str(), -1, other.identity.c_str(), -1, TRUE)
                == CSTR_EQUAL;
        });
        const auto match = matchApp(app.identity, choices);
        check(match.has_value() == (count == 1), "live snapshot ambiguity");
        if (match) check(match->pid == app.pid && match->created == app.created, "live match identity");
    }
    std::printf("Checked %zu app audio sessions.\n", choices.size());
}

void invalidSource() {
    Capture capture;
    capture.setMode(1);
    const auto initial = capture.frame().streamId;
    const auto expected = created(GetCurrentProcess());
    const auto reject = [&](DWORD pid, ULONGLONG stamp) {
        capture.start({}, pid, stamp);
        const Frame failed = waitForStart(capture);
        check(failed.failed && !failed.running && !failed.channels && failed.level == Cues{}.level,
              "invalid PID or stale app identity must not fall back to device capture");
    };
    reject(0xffffffffu, expected);
    reject(GetCurrentProcessId(), expected + 1);
    reject(GetCurrentProcessId(), 0);
    reject(0, expected);
    capture.start(std::wstring(L"output\0suffix", 13), 0);
    check(capture.frame().failed && !capture.frame().running, "truncated endpoint identity");
    capture.stop();
    check(capture.frame().status == L"Paused" && !capture.frame().failed, "pause clears failure");
    check(capture.frame().streamId != initial, "replacement snapshots retain stream boundaries");
}

void processExit() {
    wchar_t path[32768]{};
    const DWORD size = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    check(size && size < std::size(path), "test executable path");
    auto command = L"\"" + std::wstring(path) + L"\" --silent-child";
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION child{};
    check(CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                         nullptr, nullptr, &startup, &child) != FALSE, "silent test process");
    CloseHandle(child.hThread);
    Capture capture;
    const auto stamp = created(child.hProcess);
    capture.start({}, child.dwProcessId, stamp);
    check(waitForStart(capture).running, "silent child activation");
    check(WaitForSingleObject(child.hProcess, 4000) == WAIT_OBJECT_0, "silent child exit");
    check(!watchApp(child.dwProcessId, stamp), "an exited child with a retained handle cannot be reselected");
    CloseHandle(child.hProcess);
    Frame frame;
    for (int i = 0; i < 100; ++i) {
        frame = capture.frame();
        if (frame.failed) break;
        Sleep(10);
    }
    check(frame.failed && !frame.running && !frame.channels && frame.level == Cues{}.level,
          "closed source must end capture");
}

// No speaker, input, or default-device access is necessary for this check.
// Only capture the silent test program and its own short-lived child.
void processSmoke() {
    Capture capture;
    const auto expected = created(GetCurrentProcess());
    capture.start({}, GetCurrentProcessId(), expected);
    const Frame self = waitForStart(capture);
    check(self.running && !self.failed && self.channels == 2, "process capture");
    Sleep(250);
    const Frame silent = capture.frame();
    check(silent.running && silent.level == Cues{}.level, "process with no render stream");
    capture.stop();
    check(!capture.frame().running && !capture.frame().channels, "stop must clear format");
    for (int i = 0; i < 3; ++i) {
        capture.start({}, GetCurrentProcessId(), expected);
        Sleep(1);
        capture.stop();
    }
    processExit();
    std::puts("WASAPI process loopback passed: silence, rapid cancel and source exit.");
}

// This optional smoke check briefly examines live audio on the default output.
// It generates no playback and never stores audio or prints device/app names.
void smoke() {
    processSmoke();
    const auto endpoints = devices();
    appSnapshot(apps());
    std::printf("Playback devices: %zu\n", endpoints.size());
    Capture capture;
    check(!endpoints.empty(), "active output needed for live test");
    capture.start(L"{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}", 0);
    Sleep(1750); // long enough for an automatic retry
    const auto missing = capture.frame();
    check(!missing.running && !missing.channels && !missing.failed && missing.level == Cues{}.level,
          "missing pinned output must wait without switching to default");
    capture.stop();
    check(capture.frame().status == L"Paused", "pause during reconnect");
    for (const auto& id : {std::wstring{}, endpoints.front().id}) {
        capture.start(id, 0);
        const Frame output = waitForStart(capture);
        check(output.running && output.channels > 0, "endpoint capture");
        Sleep(200);
        check(capture.frame().running, "endpoint stability");
        capture.stop();
        check(!capture.frame().running && capture.frame().level == Cues{}.level, "clear on stop");
    }
    std::puts("App, default endpoint and pinned endpoint smoke passed.");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring(argv[1]) == L"--silent-child") {
        Sleep(1500);
        return 0;
    }
    if (argc == 2 && std::wstring(argv[1]) == L"--process-only") {
        processSmoke();
        return 0;
    }
    sampleFormats();
    stalledReader();
    idleTail();
    packetGap();
    packetFreshness();
    recoveryPolicy();
    packetEquivalence(48000, 2, 3, Encoding::U8, 1);
    packetEquivalence(48000, 6, 0x3f, Encoding::S24, 3);
    packetEquivalence(48000, 2, 3, Encoding::S32, 4);
    packetEquivalence(48000, 3, 0x103, Encoding::F64, 8);
    for (unsigned rate : {44100u, 48000u, 96000u}) {
        for (Encoding type : {Encoding::S16, Encoding::F32}) {
            const unsigned stride = type == Encoding::S16 ? 2 : 4;
            packetEquivalence(rate, 1, 4, type, stride);
            packetEquivalence(rate, 2, 3, type, stride);
            packetEquivalence(rate, 3, 0x103, type, stride);
            packetEquivalence(rate, 6, 0x60f, type, stride);
            packetEquivalence(rate, 8, 0x63f, type, stride);
            packetEquivalence(rate, 30, 0, type, stride);
            packetEquivalence(rate, 32, 0, type, stride);
        }
        layout(rate, 4, {8});
        layout(rate, 3, {7, 3});
        layout(rate, 0x600, {7, 3});
        layout(rate, 0x30, {8, 8});
        layout(rate, 0, {7, 3});
        layout(rate, 0x3f, {0, 2, 1, 8, 6, 4});
        layout(rate, 0x60f, {0, 2, 1, 8, 7, 3});
        layout(rate, 0x63f, {0, 2, 1, 8, 6, 4, 7, 3});
        layout(rate, 0x103, {0, 2, 5});
        layout(rate, 0, {8, 8, 8, 8, 8, 8});
        layout(rate, 3, {8, 8, 8, 8});
        layout(rate, 0xc3, {8, 8, 8, 8});
        for (DWORD mask : {3u, 0x600u, 0x3fu, 0x60fu, 0x63fu}) routeCheck(rate, mask);
    }
    Frame unsupported;
    unsupported.channels = 2;
    unsupported.mask = 0x30;
    check(!checkableLayout(unsupported), "rear pair is not supported stereo");
    unsupported.channels = 3;
    unsupported.mask = 0x604;
    check(!checkableLayout(unsupported), "surround control requires both front channels");
    dynamics();
    clearSideStability();
    clearSidePipeline();
    outputNotifications();
    responseRevisions();
    appMatching();
    invalidSource();
    std::puts("Audio format, packet equivalence, idle tails, handoff, direction, dynamics and capture scope checks passed.");
    if (argc == 2 && std::wstring(argv[1]) == L"--app-list") appSnapshot(apps());
    if (argc == 2 && std::wstring(argv[1]) == L"--live") smoke();
    return 0;
}
