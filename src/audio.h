#pragma once

#include "model.h"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace radar {

namespace audio {
// WASAPI timestamps use 100 ns units. The UI's queue expires readings on
// GetTickCount64 time, including any delay before the worker saw the packet.
struct PacketClock {
    ULONGLONG first, now, received;
    unsigned rate;
    ULONGLONG at(unsigned frames) const noexcept;
};

// Zero means the current source cannot be retried automatically.
DWORD reconnectDelay(HRESULT error, bool app) noexcept;
}

struct Device { std::wstring id, name; };
struct App {
    DWORD pid;
    std::wstring name;
    const ULONGLONG created;
    std::wstring identity{}; // Full executable path for local matching only.
};

std::vector<Device> devices();
std::vector<App> apps();
// A missing or ambiguous executable path requires another manual selection.
std::optional<App> matchApp(const std::wstring& identity);
struct CloseKernelHandle { void operator()(HANDLE h) const noexcept { CloseHandle(h); } };
using AppHandle = std::unique_ptr<void, CloseKernelHandle>;
// Check both the PID and its creation time before watching for exit.
AppHandle watchApp(DWORD pid, ULONGLONG expectedCreation);
std::optional<App> matchApp(const std::wstring& identity, const std::vector<App>& available);

class Capture {
public:
    Capture();
    ~Capture();
    // Pass the selected app's PID and creation time together, or two zeros for
    // a playback endpoint. A stale/incomplete selection always fails closed.
    void start(std::wstring deviceId, DWORD pid, ULONGLONG expected = 0);
    void stop();
    void setMode(int mode, int detection=1);
    Frame frame();

private:
    struct State;
    std::unique_ptr<State> state;
};

} // namespace radar
