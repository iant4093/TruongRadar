#include "check.h"
#include "analysis.h"
#include "audio.h"

#include <audioclient.h>
#include <commctrl.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <mutex>
#include <thread>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "ksuser.lib")

namespace radar {
namespace {
using Microsoft::WRL::ComPtr;
constexpr int playButton = 101;
constexpr int instructionWidth = 325;
constexpr wchar_t title[] = L"TruongRadar · Check directions";
constexpr const wchar_t* names[]{
    L"Front left", L"Front center", L"Front right", L"Right", L"Rear right",
    L"Rear center", L"Rear left", L"Left", L"Bass effects"
};

// Pin the actual output before showing the consent prompt. If the default
// changes during the check, never play a test on the new output.
std::wstring resolve(const std::wstring& requested) {
    if (!requested.empty()) return requested;
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> output;
    LPWSTR id = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&devices)))
        || FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &output))
        || FAILED(output->GetId(&id))) return {};
    std::wstring result = id;
    CoTaskMemFree(id);
    return result;
}

struct Probe {
    unsigned channels = 0, rate = 0;
    DWORD mask = 0;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 length = 0;

    bool open(IMMDevice* device, unsigned count, DWORD speakers, unsigned sampleRate) {
        channels = count;
        rate = sampleRate;
        mask = speakers;
        WAVEFORMATEXTENSIBLE format{};
        format.Format = {WAVE_FORMAT_EXTENSIBLE, static_cast<WORD>(channels), rate,
            4 * rate * channels, static_cast<WORD>(4 * channels), 32,
            static_cast<WORD>(sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))};
        format.Samples.wValidBitsPerSample = 32;
        format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        format.dwChannelMask = mask;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))
            || FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                         2600000, 0, &format.Format, nullptr))
            || FAILED(client->GetService(IID_PPV_ARGS(&render)))) return false;
        UINT32 capacity = 0;
        length = rate / 5;
        return SUCCEEDED(client->GetBufferSize(&capacity)) && length <= capacity && length > 0;
    }

    // Exactly 200 ms, -36 dBFS peak, with 15 ms ramps. No repeated playback.
    // For the stereo control, -1 is center and -2 is distinct simultaneous tones.
    bool play(int channel) {
        if (FAILED(client->Reset())) return false;
        BYTE* raw = nullptr;
        if (FAILED(render->GetBuffer(length, &raw))) return false;
        channelCheck::makePulse(reinterpret_cast<float*>(raw), rate, channels, mask, channel);
        return SUCCEEDED(render->ReleaseBuffer(length, 0)) && SUCCEEDED(client->Start());
    }
};

struct Result {
    std::wstring heading, body;
    int progress = 0;
    bool done = false;
};

struct Check {
    std::wstring id;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::mutex lock;
    Result latest;
    std::thread thread;
    bool finished = false;
    int displayed = -1;

    ~Check() {
        if (stop) SetEvent(stop);
        if (thread.joinable()) thread.join();
        if (stop) CloseHandle(stop);
    }

    void report(std::wstring heading, std::wstring body, int percent = 100, bool done = true) {
        std::lock_guard guard(lock);
        latest = {std::move(heading), std::move(body), percent, done};
    }

    void failed(const wchar_t* reason) {
        report(L"Check inconclusive", reason);
    }

    void run() {
        ComPtr<IMMDeviceEnumerator> outputs;
        ComPtr<IMMDevice> device;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&outputs)))
            || FAILED(outputs->GetDevice(id.c_str(), &device))) {
            return failed(L"The selected output is unavailable. Reconnect it and try again.");
        }
        Capture capture;
        capture.setMode(2);
        capture.start(id, 0);
        Frame source;
        for (int i = 0; i < 100; ++i) {
            if (WaitForSingleObject(stop, 30) != WAIT_TIMEOUT) return;
            source = capture.frame();
            if (source.running) break;
        }
        if (!source.running) return failed(L"Could not read the selected output. Check its connection.");
        const auto count = static_cast<unsigned>(source.channels);
        if (count < 2) return failed(L"This output has one channel. It can show activity only.");
        if ((source.mask & 3) != 3 || (source.mask & ~0x73fu)
            || std::popcount(source.mask) != source.channels) {
            return failed(L"Windows did not report a supported speaker layout for this output.");
        }
        ComPtr<IAudioClient> info;
        WAVEFORMATEX* raw = nullptr;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &info))
            || FAILED(info->GetMixFormat(&raw))) return failed(L"Could not inspect this output.");
        const unsigned rate = raw->nSamplesPerSec;
        CoTaskMemFree(raw);
        Probe discrete, stereo;
        if (!discrete.open(device.Get(), count, source.mask, rate)
            || (count > 2 && !stereo.open(device.Get(), 2, 3, rate))) {
            return failed(L"Windows could not open the required shared playback formats.");
        }

        const unsigned steps = count + (count > 2 ? 4u : 0u);
        const wchar_t* controls[]{L"Stereo left", L"Stereo right", L"Stereo center", L"Stereo pair"};
        std::wstring results;
        bool passed = true, effects = false;
        for (unsigned i = 0; i < steps; ++i) {
            const bool control = i >= count;
            const unsigned c = control ? i - count : i;
            const int sector = audio::sector(count, source.mask, c);
            const std::wstring name = control ? controls[c] : names[sector];
            report(L"Checking " + name,
                L"Step " + std::to_wstring(i + 1) + L" of " + std::to_wstring(steps) +
                L". Keep other apps quiet.\n\n" + results, static_cast<int>(i * 100 / steps), false);
            // Allow the heading to appear, then reject a contaminated baseline.
            if (WaitForSingleObject(stop, 240) != WAIT_TIMEOUT) return;
            capture.frame();
            if (WaitForSingleObject(stop, 80) != WAIT_TIMEOUT) return;
            const auto before = capture.frame();
            if (!before.running || before.channels != source.channels || before.mask != source.mask)
                return failed(L"The output changed during the check. Try again.");
            if (*std::max_element(before.level.begin(), before.level.end()) > .1f)
                return failed(L"Other audio is active. Pause the game and other apps, then try again.");

            Probe& probe = control ? stereo : discrete;
            const int channel = control && c >= 2 ? 1 - static_cast<int>(c) : static_cast<int>(c);
            if (!probe.play(channel)) return failed(L"Windows could not play this channel.");
            audio::Cues peaks;
            const ULONGLONG deadline = GetTickCount64() + 300;
            do {
                if (WaitForSingleObject(stop, 15) != WAIT_TIMEOUT) {
                    probe.client->Stop();
                    return;
                }
                const Frame frame = capture.frame();
                if (!frame.running || frame.mask != source.mask || frame.channels != source.channels) {
                    probe.client->Stop();
                    return failed(L"The output changed during the check. Try again.");
                }
                peaks.include({frame.level, frame.accent});
            } while (GetTickCount64() < deadline);
            if (FAILED(probe.client->Stop())) return failed(L"Could not finish checking this channel.");

            using channelCheck::Verdict;
            const auto verdict = channelCheck::score(peaks.level, sector, control, control && c >= 2);
            const bool ok = verdict == Verdict::Passed;
            effects |= verdict == Verdict::SurroundFromStereo;
            passed &= ok;
            results += name + (ok ? L"   ·   Passed\n" :
                               verdict == Verdict::Weak ? L"   ·   Signal missing or too low\n" :
                               L"   ·   Other channels active\n");
        }
        if (effects) {
            report(L"Stereo reached side or rear channels",
                results + L"\nSurround effects or other audio may be present. Keep left and right coverage.");
        } else if (!passed) {
            report(L"Check inconclusive",
                results + L"\nCheck the output configuration and other apps. Existing settings are unchanged.");
        } else {
            report(count > 2 ? L"Channel separation passed" : L"Left and right passed",
                results + L"\nThis checks the Windows mix. Games can send fewer channels. "
                          L"Physical speaker wiring and your listening experience cannot be checked here.");
        }
    }

    void begin(HWND dialog) {
        SendMessageW(dialog, TDM_ENABLE_BUTTON, playButton, FALSE);
        SetDlgItemTextW(dialog, IDCANCEL, L"Stop");
        report(L"Checking output…", L"Preparing the channel check.", 0, false);
        try {
            thread = std::thread([this] {
                const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (FAILED(hr)) return failed(L"Could not initialize Windows audio.");
                run();
                CoUninitialize();
            });
        } catch (const std::system_error&) {
            failed(L"Could not start the channel check.");
            refresh(dialog);
        }
    }

    void refresh(HWND dialog) {
        Result result;
        {
            std::lock_guard guard(lock);
            if (latest.progress == displayed) return;
            result = latest;
        }
        displayed = result.progress;
        SendMessageW(dialog, TDM_SET_ELEMENT_TEXT, TDE_MAIN_INSTRUCTION,
                     reinterpret_cast<LPARAM>(result.heading.c_str()));
        SendMessageW(dialog, TDM_SET_ELEMENT_TEXT, TDE_CONTENT,
                     reinterpret_cast<LPARAM>(result.body.c_str()));
        SendMessageW(dialog, TDM_SET_PROGRESS_BAR_POS, result.progress, 0);
        if (result.done) {
            finished = true;
            SetDlgItemTextW(dialog, IDCANCEL, L"Close");
        }
    }
};

HRESULT CALLBACK onDialog(HWND dialog, UINT message, WPARAM button, LPARAM, LONG_PTR context) {
    auto& check = *reinterpret_cast<Check*>(context);
    if (message == TDN_BUTTON_CLICKED) {
        if (button == playButton) {
            if (!check.thread.joinable() && !check.finished) check.begin(dialog);
            return S_FALSE;
        }
        SetEvent(check.stop);
    } else if (message == TDN_TIMER && check.thread.joinable() && !check.finished) {
        check.refresh(dialog);
    }
    return S_OK;
}
} // namespace

void checkDirections(HWND owner, const std::wstring& deviceId) {
    Check check;
    check.id = resolve(deviceId);
    std::wstring name;
    for (const auto& device : devices()) {
        if (device.id == check.id) name = device.name;
    }
    if (name.empty() || !check.stop) {
        MessageBoxW(owner, L"Select an available playback output before checking directions.",
                    title, MB_OK | MB_ICONINFORMATION);
        return;
    }
    const auto instructions = L"Output: " + name +
        L"\n\nThis plays short test sounds, one channel at a time. Surround outputs also get "
        L"a stereo control. Set a comfortable volume and pause other audio first. "
        L"Your mix is measured locally. No audio is saved.\n\n"
        L"Follow the results by sight. Stop at any time. Volume, mute and routing stay unchanged.";
    const TASKDIALOG_BUTTON play{playButton, L"Play test sounds"};
    TASKDIALOGCONFIG config{};
    config.cbSize = sizeof config;
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW
        | TDF_SHOW_PROGRESS_BAR | TDF_CALLBACK_TIMER;
    config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    config.pszWindowTitle = title;
    config.pszMainInstruction = L"Check directions with sound?";
    config.pszContent = instructions.c_str();
    config.cButtons = 1;
    config.pButtons = &play;
    config.nDefaultButton = IDCANCEL;
    config.pfCallback = onDialog;
    config.lpCallbackData = reinterpret_cast<LONG_PTR>(&check);
    config.cxWidth = instructionWidth;
    if (FAILED(TaskDialogIndirect(&config, nullptr, nullptr, nullptr))) {
        MessageBoxW(owner, L"Could not open the output check.", title, MB_OK | MB_ICONERROR);
    }
}
} // namespace radar
