#pragma once

#include "side.h"
#include <windows.h>
#include <array>
#include <string>

namespace radar {
// Clockwise from front left. The last slot represents undirected activity.
struct Frame {
    std::array<float, 9> level{}, accent{};
    int channels = 0;
    DWORD mask = 0;
    bool running = false;
    std::wstring status;
    bool failed = false;
    // Preserve stream boundaries even when the UI misses the transition frame.
    ULONGLONG streamId{}, discontinuities{};
    SideCue side{};
    bool events = false;
};
struct Options {
    int style = 0;
    int radius = 120;
    int thickness = 7;
    int opacity = 90;
    int x = 0, y = 0;
    COLORREF color = RGB(102, 232, 206);
    bool contrast = true;
    bool reduced = false;
    int emphasis = 0;
    bool indicator = false;
    bool operator==(const Options&) const = default;
};
}
