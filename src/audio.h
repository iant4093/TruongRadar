#pragma once

#include "model.h"
#include <memory>
#include <string>
#include <vector>

namespace radar {

struct Device { std::wstring id, name; };
struct App { DWORD pid; std::wstring name; const ULONGLONG created; };

std::vector<Device> devices();
std::vector<App> apps();

class Capture {
public:
    Capture();
    ~Capture();
    // Pass the selected app's PID and creation time together, or two zeros for
    // a playback endpoint. A stale/incomplete selection always fails closed.
    void start(std::wstring deviceId, DWORD pid, ULONGLONG expected = 0);
    void stop();
    void setMode(int mode);
    Frame frame();

private:
    struct State;
    std::unique_ptr<State> state;
};

} // namespace radar
