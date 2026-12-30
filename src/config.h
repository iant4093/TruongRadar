#pragma once
#include "model.h"
#include <vector>

namespace radar {
struct Profile {
    std::wstring name = L"Default", device, sourceName, monitor, companionMonitor, identity;
    Options view;
    int mode = 0, gain = 100, trail = 180, destination = 0, coverage = 0;
    int detection = 1;
    bool application = true;
    bool operator==(const Profile&) const = default;
};

struct Config {
    std::vector<Profile> profiles{Profile{}};
    int active = 0, theme = 0, rate = 60, hotkey = 1, page = 0;
    int left = CW_USEDEFAULT, top = CW_USEDEFAULT;
    bool tray = true;
    // Only for this session. Never replace settings this build failed to load.
    bool readOnly = false;
    bool operator==(const Config&) const = default;
    Profile& profile() { return profiles.at(active); }
    const Profile& profile() const { return profiles.at(active); }
};

std::wstring dataFolder();
bool save(const Config& data);
Config load();
bool startupEnabled();
bool setStartup(bool enable);
}
