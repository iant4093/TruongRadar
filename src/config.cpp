#include "config.h"
#include <shlobj.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace radar {
using namespace winrt::Windows::Data::Json;
using namespace std;
namespace fs = std::filesystem;
constexpr size_t maxSettingsBytes = 262144;

wstring dataFolder() {
    wchar_t test[4096]{};
    const auto size = GetEnvironmentVariableW(L"TRUONGRADAR_TEST_DIR", test, ARRAYSIZE(test));
    if (size && size < ARRAYSIZE(test)) return test;
    PWSTR ptr = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &ptr))) return {};
    wstring dir(ptr);
    CoTaskMemFree(ptr);
    return dir + L"\\TruongRadar";
}

static JsonObject writeProfile(const Profile& p) {
    JsonObject j;
    const auto& v = p.view;
    auto number = [&](const wchar_t* key, int n) { j.SetNamedValue(key, JsonValue::CreateNumberValue(n)); };
    j.SetNamedValue(L"name", JsonValue::CreateStringValue(p.name));
    j.SetNamedValue(L"device", JsonValue::CreateStringValue(p.device));
    j.SetNamedValue(L"source", JsonValue::CreateStringValue(p.sourceName));
    j.SetNamedValue(L"identity", JsonValue::CreateStringValue(p.identity));
    j.SetNamedValue(L"monitor", JsonValue::CreateStringValue(p.monitor));
    j.SetNamedValue(L"companion", JsonValue::CreateStringValue(p.companionMonitor));
    number(L"mode", p.mode); number(L"gain", p.gain); number(L"trail", p.trail);
    number(L"detection", p.detection);
    number(L"destination", p.destination); number(L"coverage", p.coverage);
    number(L"style", v.style); number(L"radius", v.radius); number(L"thickness", v.thickness);
    number(L"opacity", v.opacity); number(L"x", v.x); number(L"y", v.y);
    number(L"color", v.color); number(L"emphasis", v.emphasis);
    j.SetNamedValue(L"appOnly", JsonValue::CreateBooleanValue(p.application));
    j.SetNamedValue(L"contrast", JsonValue::CreateBooleanValue(v.contrast));
    j.SetNamedValue(L"indicator", JsonValue::CreateBooleanValue(v.indicator));
    j.SetNamedValue(L"reduced", JsonValue::CreateBooleanValue(v.reduced));
    return j;
}

bool save(const Config& data) {
    if (data.readOnly || data.profiles.empty() || data.profiles.size() > 32) return false;
    try {
        const fs::path dir = dataFolder();
        if (dir.empty()) return false;
        fs::create_directories(dir);
        JsonObject j;
        auto number = [&](const wchar_t* key, int n) { j.SetNamedValue(key, JsonValue::CreateNumberValue(n)); };
        number(L"version", 1); number(L"active", data.active); number(L"theme", data.theme);
        number(L"rate", data.rate); number(L"hotkey", data.hotkey); number(L"page", data.page);
        number(L"left", data.left); number(L"top", data.top);
        j.SetNamedValue(L"tray", JsonValue::CreateBooleanValue(data.tray));
        JsonArray profiles;
        for (auto& p : data.profiles) profiles.Append(writeProfile(p));
        j.SetNamedValue(L"profiles", profiles);
        const auto text = winrt::to_string(j.Stringify());
        if (text.size() > maxSettingsBytes) return false;
        const auto temp = dir / L"settings.tmp";
        ofstream output(temp, ios::binary | ios::trunc);
        output << text;
        output.close();
        return output.good() && MoveFileExW(temp.c_str(), (dir / L"settings.json").c_str(),
                                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } catch (...) { return false; }
}

static int number(const JsonObject& obj, const wchar_t* key, int fallback, int lo, int hi) {
    const double n = obj.GetNamedNumber(key, fallback);
    return n >= lo && n <= hi ? static_cast<int>(n) : fallback;
}

Config load() {
    Config c;
    auto unavailable = [] {
        Config defaults;
        defaults.readOnly = true;
        return defaults;
    };
    try {
        const fs::path dir = dataFolder();
        if (dir.empty()) return unavailable();
        const auto file = dir / L"settings.json";
        if (!fs::exists(file)) return c;
        const auto size = fs::file_size(file);
        if (!size || size > maxSettingsBytes) return unavailable();
        ifstream in(file, ios::binary);
        string text(static_cast<size_t>(size), '\0');
        if (!in.read(text.data(), static_cast<streamsize>(size)) || in.peek() != EOF)
            return unavailable();
        const auto j = JsonObject::Parse(winrt::to_hstring(text));
        if (j.GetNamedNumber(L"version", 0) != 1) return unavailable();
        c.profiles.clear();
        for (auto item : j.GetNamedArray(L"profiles")) {
            if (c.profiles.size() == 32) return unavailable();
            const auto o = item.GetObject();
            Profile p;
            p.name = o.GetNamedString(L"name", L"Default");
            p.device = o.GetNamedString(L"device", L"");
            p.sourceName = o.GetNamedString(L"source", L"");
            p.identity = o.GetNamedString(L"identity", L"");
            p.monitor = o.GetNamedString(L"monitor", L"");
            p.companionMonitor = o.GetNamedString(L"companion", L"");
            p.application = o.GetNamedBoolean(L"appOnly", true);
            // Following the default playback device is an explicit empty
            // string. A missing or damaged pinned output is never consent.
            if (!p.application && (!o.HasKey(L"device") ||
                o.GetNamedValue(L"device").ValueType()!=JsonValueType::String ||
                p.device.find(L'\0')!=wstring::npos)) return unavailable();
            p.mode = number(o, L"mode", 0, 0, 4); p.gain = number(o, L"gain", 100, 25, 250);
            p.detection = number(o, L"detection", 1, 0, 2);
            p.trail = number(o, L"trail", 180, 0, 800);
            p.destination = number(o, L"destination", 0, 0, 2);
            p.coverage = number(o, L"coverage", 0, 0, 2);
            if (p.application && p.coverage == 1) p.coverage = 0;
            auto& v = p.view;
            v.style = number(o, L"style", 0, 0, 2);
            v.radius = number(o, L"radius", 120, 40, 300);
            v.thickness = number(o, L"thickness", 7, 2, 30);
            v.opacity = number(o, L"opacity", 90, 15, 100);
            v.x = number(o, L"x", 0, -8192, 8192); v.y = number(o, L"y", 0, -8192, 8192);
            v.color = number(o, L"color", RGB(102,232,206), 0, 0xffffff);
            v.emphasis = number(o, L"emphasis", 0, 0, 3);
            v.contrast = o.GetNamedBoolean(L"contrast", true);
            v.indicator = o.GetNamedBoolean(L"indicator", false);
            v.reduced = o.GetNamedBoolean(L"reduced", false);
            c.profiles.push_back(p);
        }
        if (c.profiles.empty()) return unavailable();
        c.active = number(j, L"active", 0, 0, static_cast<int>(c.profiles.size() - 1));
        c.theme = number(j, L"theme", 0, 0, 9);
        c.rate = number(j, L"rate", 60, 30, 60)==30 ? 30 : 60;
        c.hotkey = number(j, L"hotkey", 1, 0, 4);
        c.page = number(j, L"page", 0, 0, 3);
        c.tray = j.GetNamedBoolean(L"tray", true);
        c.left = number(j, L"left", CW_USEDEFAULT, -65535, 65535);
        c.top = number(j, L"top", CW_USEDEFAULT, -65535, 65535);
    } catch (...) { return unavailable(); }
    return c;
}

constexpr auto runKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static wstring startupCommand() {
    wchar_t path[32768]{};
    if (!GetModuleFileNameW(nullptr, path, ARRAYSIZE(path))) return {};
    return L"\"" + wstring(path) + L"\" --tray";
}
bool startupEnabled() {
    wchar_t buf[32768]{};
    DWORD len = sizeof buf;
    return RegGetValueW(HKEY_CURRENT_USER, runKey, L"TruongRadar", RRF_RT_REG_SZ, nullptr, buf, &len)
        == ERROR_SUCCESS && startupCommand() == buf;
}
bool setStartup(bool enable) {
    if (!enable) return !startupEnabled() || RegDeleteKeyValueW(
        HKEY_CURRENT_USER, runKey, L"TruongRadar") == ERROR_SUCCESS;
    const auto cmd = startupCommand();
    return !cmd.empty() && RegSetKeyValueW(HKEY_CURRENT_USER, runKey, L"TruongRadar",
        REG_SZ, cmd.c_str(), static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
}
