#include "analysis.h"
#include "audio.h"
#include "check.h"
#include "signal.h"

#include <cstdio>
#include <cstdlib>
#include <limits>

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
        const int mode = p % 3;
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
        check(expectedPeaks.level == peaks.level && expectedPeaks.accent == peaks.accent, "packet changed peak");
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
    capture.start({}, child.dwProcessId, created(child.hProcess));
    check(waitForStart(capture).running, "silent child activation");
    check(WaitForSingleObject(child.hProcess, 4000) == WAIT_OBJECT_0, "silent child exit");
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

// This optional smoke check briefly examines live audio on the default output.
// It generates no playback and never stores audio or prints device/app names.
void smoke() {
    const auto endpoints = devices();
    appSnapshot(apps());
    std::printf("Playback devices: %zu\n", endpoints.size());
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
    sampleFormats();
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
    appMatching();
    invalidSource();
    std::puts("Audio format, packet equivalence, direction, dynamics, app identity and capture scope checks passed.");
    if (argc == 2 && std::wstring(argv[1]) == L"--app-list") appSnapshot(apps());
    if (argc == 2 && std::wstring(argv[1]) == L"--live") smoke();
    return 0;
}
