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
    p.name = L"Chơi 🎧"; p.coverage = 1; p.view.y = -50; p.view.indicator=true;
    original.profiles[0].identity=L"Test app";
    assert(save(original));
    const auto copy = load();
    assert(copy.active == 1 && copy.theme == 8 && copy.profiles.size() == 2);
    assert(copy.profiles[1].name == p.name && copy.profiles[1].view.y == -50);
    assert(copy.profiles[1].coverage == 1 && !copy.profiles[1].application);
    assert(copy.profiles[0].identity==L"Test app" && copy.profiles[1].view.indicator);
    const auto file = fs::path(dataFolder()) / L"settings.json";
    std::ofstream(file) << "{bad";
    assert(load().active == 0 && load().profile().application);
    std::ofstream(file) << R"({"version":1,"profiles":[{"style":30,"gain":-20}],"active":9})";
    assert(load().profile().view.style == 0 && load().profile().gain == 100);
    fs::remove(file);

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
    RoUninitialize();
    std::cout << "Settings, coverage, silent demo and decay passed.\n";
}
