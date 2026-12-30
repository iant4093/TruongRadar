#include "signal.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <roapi.h>

int wmain() {
    using namespace radar;
    namespace fs = std::filesystem;
    if (!GetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR", nullptr, 0)) return 2;
    if (FAILED(RoInitialize(RO_INIT_SINGLETHREADED))) return 3;
    Config original;
    original.theme = 8;
    original.profiles.push_back({});
    original.active = 1;
    auto& p = original.profile();
    p.view.style = 2; p.device = L"Test output"; p.application = false;
    p.view.emphasis = 3;
    p.name = L"Chơi 🎧"; p.coverage = 1; p.view.y = -50; p.view.indicator=true;
    original.profiles[0].identity=L"Test app";
    original.profiles[0].mode=3;
    p.mode=4; p.detection=2;
    assert(save(original));
    const auto copy = load();
    assert(copy.active == 1 && copy.theme == 8 && copy.profiles.size() == 2);
    assert(copy.profiles[1].name == p.name && copy.profiles[1].view.y == -50);
    assert(copy.profiles[1].coverage == 1 && !copy.profiles[1].application);
    assert(copy.profiles[0].identity==L"Test app" && copy.profiles[1].view.indicator);
    assert(copy.profiles[0].view.emphasis==0 && copy.profiles[1].view.emphasis==3);
    assert(copy.profiles[0].mode==3 && copy.profiles[1].mode==4);
    assert(copy.profiles[0].detection==1 && copy.profiles[1].detection==2);
    p.mode=0; p.detection=1;
    const auto file = fs::path(dataFolder()) / L"settings.json";
    // The controller persists on close. A fallback after a failed load must
    // never overwrite an unreadable file or one from a newer release.
    auto preserve = [&](const std::string& bytes) {
        std::ofstream(file, std::ios::binary) << bytes;
        auto fallback=load();
        assert(fallback.readOnly && fallback.active==0 && fallback.profile().application);
        fallback.theme=7;
        assert(!save(fallback));
        std::ifstream in(file,std::ios::binary);
        assert(std::string(std::istreambuf_iterator<char>(in), {})==bytes);
    };
    preserve("");
    preserve("{bad");
    preserve(R"({"version":2,"profiles":[{"name":"Keep this"}]})");
    preserve(R"({"version":1,"profiles":[]})");
    preserve(R"({"version":1,"profiles":[{"appOnly":false}]})");
    preserve(R"({"version":1,"profiles":[{"appOnly":false,"device":99}]})");
    preserve(R"({"version":1,"profiles":[{"appOnly":false,"device":"bad\u0000output"}]})");
    std::ofstream(file) << R"({"version":1,"profiles":[{"appOnly":false,"device":""}]})";
    const auto follow=load();
    assert(!follow.readOnly && !follow.profiles[0].application && follow.profiles[0].device.empty());
    preserve(std::string(262145,'x'));
    std::string tooMany=R"({"version":1,"profiles":[{})";
    for (int i=0;i<32;++i) tooMany+=",{}";
    preserve(tooMany+"]}");
    assert(save(original));
    Config tooLong=original;
    tooLong.profile().identity=std::wstring(262145,L'x');
    assert(!save(tooLong) && load().profile().name==p.name);
    std::ofstream(file) << R"({"version":1,"profiles":[{"appOnly":true,"coverage":1}]})";
    assert(load().profile().coverage == 0 && !load().readOnly);
    std::ofstream(file) << R"({"version":1,"profiles":[{"style":30,"gain":-20,"emphasis":4,"mode":5,"detection":3}],"active":9})";
    assert(load().profile().view.style == 0 && load().profile().gain == 100);
    assert(load().profile().view.emphasis == 0);
    assert(load().profile().mode == 0 && load().profile().detection==1);
    fs::remove(file);
    assert(!load().readOnly);

    Frame f = example(0, 0);
    applyCoverage(f, 0);
    assert(f.level[7] > .5f && f.level[3] > 0 && f.level[0] == 0 && f.level[6] == 0);
    applyCoverage(f, 2);
    assert(f.level[8] > .5f && f.level[7] == 0);
    f = example(0, 0); f.mask = 0; applyCoverage(f, 1);
    assert(f.level[8] > .5f && f.level[0] == 0);
    Envelope e;
    f = example(0, 0);
    assert(e.update(f, p, 100).level[0] > 0);
    f.level.fill(0);
    assert(e.update(f, p, 101).level[0] > 0);
    assert(e.update(f, p, 400).level[0] == 0);
    e.update(example(0, 0), p, 500);
    e.update({}, p, 501);
    assert(e.update(f, p, 502).level[0] == 0);

    // The UI can observe two running frames without polling in the middle
    // of a discontinuity or a same-format reconnect.
    Frame left = example(0, 1), right = example(1200, 1);
    left.accent[7] = 1.f;
    left.streamId = right.streamId = 17;
    p.trail = 700;
    e.update(left, p, 1000);
    auto held = e.update(right, p, 1016);
    assert(held.level[7] > 0 && held.accent[7] > 0 && held.level[3] > 0);
    ++right.discontinuities;
    assert(sameStream(left, right)); // A packet gap preserves the selected output.
    const auto afterGap = e.update(right, p, 1032);
    assert(afterGap.level[7] == 0 && afterGap.accent[7] == 0 && afterGap.level[3] > 0);
    left.discontinuities = right.discontinuities;
    left.streamId += 2;
    assert(!sameStream(left, right)); // Reconnecting and live both replaced the snapshot.
    const auto reconnected = e.update(left, p, 1048);
    assert(reconnected.level[3] == 0 && reconnected.level[7] > 0);
    left.failed = true;
    const auto failed = e.update(left, p, 1064);
    assert(failed.level == Frame{}.level && failed.accent == Frame{}.accent);

    constexpr int sweep[]{0, 1, 2, 3, 4, 6, 7, 0};
    for (size_t i = 0; i < std::size(sweep); ++i) {
        const auto demo = example(i * 720, 2);
        assert(demo.mask == 0x63f && demo.channels == 8);
        for (int j = 0; j < 9; ++j) assert((demo.level[j] > 0) == (j == sweep[i]));
    }
    RoUninitialize();
    std::cout << "Settings, coverage, silent demo and decay passed.\n";
}
