#include "audio.h"
#include "analysis.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <initguid.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl.h>
#include "outputwatch.h"

#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "ksuser.lib")

namespace radar {
namespace {
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;

struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    bool ready() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
};

using Handle = std::unique_ptr<void, CloseKernelHandle>;
struct FreeOnExit { void operator()(void* p) const { CoTaskMemFree(p); } };

ComPtr<IMMDeviceEnumerator> enumerator() {
    ComPtr<IMMDeviceEnumerator> result;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(&result));
    return result;
}

template<class F> void playbackDevices(F visit) {
    Apartment com;
    if (!com.ready()) return;
    auto endpoints = enumerator();
    ComPtr<IMMDeviceCollection> collection;
    UINT count = 0;
    if (!endpoints || FAILED(endpoints->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection))
        || FAILED(collection->GetCount(&count))) return;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (SUCCEEDED(collection->Item(i, &device))) visit(device.Get());
    }
}

ULONGLONG creationTime(HANDLE process) {
    FILETIME start{}, end{}, kernel{}, user{};
    if (!GetProcessTimes(process, &start, &end, &kernel, &user)) return 0;
    return (static_cast<ULONGLONG>(start.dwHighDateTime) << 32) | start.dwLowDateTime;
}

// Keep the full Win32 path returned by QueryFullProcessImageNameW. Normalize
// separators and drive spelling without resolving links or opening any file.
std::wstring normalizeIdentity(std::wstring path) {
    if (path.empty() || path.size() >= 32768 || path.find(L'\0') != std::wstring::npos) return {};
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.size() >= 4 && path[1] == L':' && path[2] == L'\\') {
        if (path[0] >= L'a' && path[0] <= L'z') path[0] -= L'a' - L'A';
        if (path[0] < L'A' || path[0] > L'Z') return {};
    } else if (!path.starts_with(L"\\\\")) return {};
    if (path.back() == L'\\') return {};
    return path;
}

struct Format {
    unsigned channels{}, rate{}, stride{};
    DWORD mask{};
    audio::Encoding type{};

    bool parse(const WAVEFORMATEX& fmt) {
        channels = fmt.nChannels;
        rate = fmt.nSamplesPerSec;
        stride = fmt.wBitsPerSample / 8;
        if (!channels || channels > 32 || rate < 8000 || rate > 768000
            || fmt.nBlockAlign != stride * channels) return false;
        WORD tag = fmt.wFormatTag;
        if (tag == WAVE_FORMAT_EXTENSIBLE) {
            if (fmt.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) return false;
            const auto& ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(fmt);
            mask = ext.dwChannelMask;
            if (ext.SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) tag = WAVE_FORMAT_IEEE_FLOAT;
            else if (ext.SubFormat == KSDATAFORMAT_SUBTYPE_PCM) tag = WAVE_FORMAT_PCM;
            else return false;
        }
        if (channels == 2 && !mask) mask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        if (tag == WAVE_FORMAT_IEEE_FLOAT) {
            if (fmt.wBitsPerSample == 32) type = audio::Encoding::F32;
            else if (fmt.wBitsPerSample == 64) type = audio::Encoding::F64;
            else return false;
        } else if (tag == WAVE_FORMAT_PCM) {
            switch (fmt.wBitsPerSample) {
            case 8:  type = audio::Encoding::U8; break;
            case 16: type = audio::Encoding::S16; break;
            case 24: type = audio::Encoding::S24; break;
            case 32: type = audio::Encoding::S32; break;
            default: return false;
            }
        } else return false;
        return true;
    }
};

// The async callback owns its event and parameters, never a pointer into the UI
// or capture worker. It can safely complete after a cancelled activation.
class Activation final : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
    IActivateAudioInterfaceCompletionHandler, Microsoft::WRL::FtmBase> {
public:
    Handle complete{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    PROPVARIANT blob{};

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        SetEvent(complete.get());
        return S_OK;
    }
};

HRESULT activateApp(DWORD pid, HANDLE process, HANDLE stop, ComPtr<IAudioClient>& client) {
    auto callback = Make<Activation>();
    if (!callback || !callback->complete) return E_OUTOFMEMORY;
    callback->params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    callback->params.ProcessLoopbackParams = {pid, PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE};
    callback->blob.vt = VT_BLOB;
    callback->blob.blob = {sizeof(callback->params), reinterpret_cast<BYTE*>(&callback->params)};
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient), &callback->blob, callback.Get(), &operation);
    if (FAILED(hr)) return hr;
    HANDLE waits[]{stop, process, callback->complete.get()};
    if (WaitForMultipleObjects(3, waits, FALSE, 6000) != WAIT_OBJECT_0 + 2) return E_ABORT;
    ComPtr<IUnknown> unknown;
    HRESULT result = E_FAIL;
    hr = operation->GetActivateResult(&result, &unknown);
    if (FAILED(hr)) return hr;
    if (FAILED(result)) return result;
    return unknown ? unknown.As(&client) : E_NOINTERFACE;
}

struct WatchOutput {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<audio::OutputChange> callback;

    bool subscribe(IMMDeviceEnumerator* source, const std::wstring& id) {
        callback = Make<audio::OutputChange>(id);
        if (!callback || !callback->changed ||
            FAILED(source->RegisterEndpointNotificationCallback(callback.Get()))) return false;
        devices = source;
        return true;
    }
    ~WatchOutput() {
        if (devices) devices->UnregisterEndpointNotificationCallback(callback.Get());
    }
};

const wchar_t* errorText(HRESULT hr, bool app) {
    if (hr == AUDCLNT_E_SERVICE_NOT_RUNNING) return L"Windows Audio is unavailable";
    if (hr == AUDCLNT_E_DEVICE_IN_USE) return L"Output in exclusive use";
    if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT) return L"Unsupported audio format";
    if (hr == AUDCLNT_E_WRONG_ENDPOINT_TYPE) return L"Choose a Windows playback output";
    if (hr == E_ACCESSDENIED) return L"Audio access denied";
    if (app) return L"App capture unavailable. Check the app or Windows version.";
    return L"Output unavailable. Reconnecting…";
}

} // namespace

ULONGLONG audio::PacketClock::at(unsigned frames) const noexcept {
    if (!first || first >= now || !rate) return received;
    const auto duration = (10000000ull * frames + rate / 2) / rate;
    const auto elapsed = now - first;
    if (elapsed <= duration) return received;
    const auto delay = (elapsed - duration) / 10000;
    return delay < received ? received - delay : 0;
}

DWORD audio::reconnectDelay(HRESULT error, bool app) noexcept {
    if (error == AUDCLNT_E_DEVICE_INVALIDATED || error == AUDCLNT_E_RESOURCES_INVALIDATED)
        return 150;
    if (error == AUDCLNT_E_SERVICE_NOT_RUNNING || error == RPC_E_DISCONNECTED ||
        error == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE)) return 1500;
    if (app || error == AUDCLNT_E_UNSUPPORTED_FORMAT || error == E_ACCESSDENIED ||
        error == AUDCLNT_E_WRONG_ENDPOINT_TYPE) return 0;
    return 1500;
}

AppHandle watchApp(DWORD pid, ULONGLONG expectedCreation) {
    if (!pid || !expectedCreation) return {};
    AppHandle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process || expectedCreation != creationTime(process.get()) ||
        WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) return {};
    return process;
}

std::vector<Device> devices() {
    std::vector<Device> list;
    playbackDevices([&](IMMDevice* device) {
        LPWSTR raw = nullptr;
        if (FAILED(device->GetId(&raw))) return;
        std::unique_ptr<wchar_t, FreeOnExit> id(raw);
        ComPtr<IPropertyStore> properties;
        PROPVARIANT name{};
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))
            && SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name))
            && name.vt == VT_LPWSTR && name.pwszVal) {
            list.push_back({id.get(), name.pwszVal});
        }
        PropVariantClear(&name);
    });
    return list;
}

std::vector<App> apps() {
    const auto byName = [](const App& a, const App& b) {
        const int order = _wcsicmp(a.name.c_str(), b.name.c_str());
        return order == 0 ? a.pid < b.pid : order < 0;
    };
    std::set<App, decltype(byName)> list(byName);
    std::set<DWORD> seen;
    playbackDevices([&](IMMDevice* device) {
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        int count = 0;
        if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager))
            || FAILED(manager->GetSessionEnumerator(&sessions))
            || FAILED(sessions->GetCount(&count))) return;
        for (int i = 0; i < count; ++i) {
            ComPtr<IAudioSessionControl> session;
            ComPtr<IAudioSessionControl2> session2;
            AudioSessionState activity{};
            DWORD pid = 0;
            if (FAILED(sessions->GetSession(i, &session)) || FAILED(session.As(&session2))
                || FAILED(session->GetState(&activity)) || activity == AudioSessionStateExpired
                || session2->GetProcessId(&pid) != S_OK || !pid || pid == GetCurrentProcessId()
                || seen.contains(pid)) continue;
            Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
            if (!process || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) continue;
            const auto creation = creationTime(process.get());
            wchar_t path[32768]{};
            DWORD size = static_cast<DWORD>(std::size(path));
            if (!creation || !QueryFullProcessImageNameW(process.get(), 0, path, &size)) continue;
            auto identity = normalizeIdentity(std::wstring(path, size));
            if (identity.empty()) continue;
            auto name = identity.substr(identity.find_last_of(L'\\') + 1);
            seen.insert(pid);
            list.insert({pid, std::move(name), creation, std::move(identity)});
        }
    });
    return {list.begin(), list.end()};
}

std::optional<App> matchApp(const std::wstring& identity, const std::vector<App>& available) {
    const auto path = normalizeIdentity(identity);
    if (path.empty()) return std::nullopt;
    const App* match = nullptr;
    for (const auto& app : available) {
        // Windows path comparison is ordinal, independent of the user's locale.
        const auto candidate = normalizeIdentity(app.identity);
        if (candidate.empty() ||
            CompareStringOrdinal(path.c_str(), -1, candidate.c_str(), -1, TRUE) != CSTR_EQUAL) continue;
        if (match || !app.pid || !app.created) return std::nullopt;
        match = &app;
    }
    if (!match) return std::nullopt;
    return *match;
}

std::optional<App> matchApp(const std::wstring& identity) {
    if (identity.empty()) return std::nullopt;
    return matchApp(identity, apps());
}

struct Capture::State {
    Handle cancel{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::thread worker;
    // Response and detection are published together. Higher bits distinguish
    // even a round trip to the same settings between two capture callbacks.
    static constexpr uint64_t modeMask = 7;
    static constexpr uint64_t settingsMask = 31;
    std::atomic<uint64_t> mode{};
    std::mutex lock;
    Frame snapshot;
    audio::CueBuffer shared;

    void status(const wchar_t* text, const Format* format = nullptr, bool terminal = false) {
        std::lock_guard guard(lock);
        shared = {};
        shared.revision = mode.load(std::memory_order_relaxed);
        const ULONGLONG nextStream = snapshot.streamId + 1;
        snapshot = {};
        snapshot.streamId = nextStream;
        snapshot.status = text;
        snapshot.failed = terminal;
        if (format) {
            snapshot.running = true;
            snapshot.channels = static_cast<int>(format->channels);
            snapshot.mask = format->mask;
        }
    }

    void fail(const wchar_t* text) { status(text, nullptr, true); }

    Frame read() {
        std::lock_guard guard(lock);
        Frame result = snapshot;
        const ULONGLONG now = GetTickCount64();
        const auto cues = shared.take(now);
        result.level = cues.level;
        result.accent = cues.accent;
        result.side = cues.side;
        result.discontinuities = shared.discontinuities;
        if (result.running && (!shared.audible || now - shared.audible > 700))
            result.status = L"Waiting for sound";
        else if (result.running && result.channels > 1 && (std::popcount(result.mask) != result.channels
            || (result.mask & ~0x73fu) || (result.channels == 2 && result.mask != 3 && result.mask != 0x600)))
            result.status = L"Unrecognized channel map";
        return result;
    }

    HRESULT stream(IAudioClient* client, const Format& format, HANDLE ready, HANDLE change, HANDLE process) {
        ComPtr<IAudioCaptureClient> capture;
        HRESULT hr = client->SetEventHandle(ready);
        if (FAILED(hr)) return hr;
        hr = client->GetService(IID_PPV_ARGS(&capture));
        if (FAILED(hr)) return hr;
        audio::Analyzer analyzer(format.rate, format.channels, format.mask);
        audio::Cues current;
        audio::CueBuffer queued;
        queued.revision = mode.load(std::memory_order_relaxed);
        ULONGLONG lastPacket = 0, lastSample = 0;
        const unsigned block = std::max(1u, (format.rate + 62) / 125);
        int preset = static_cast<int>(queued.revision & modeMask);
        analyzer.setDetection(static_cast<int>((queued.revision >> 3) & 3u));
        constexpr DWORD tailWait = 20, idleWait = 100;
        const auto idle = [&](bool waited) {
            const auto age = GetTickCount64() - lastPacket;
            if (analyzer.hasTail() && (waited || age >= tailWait)) {
                // A tail is a one-shot peak, never a sustained current value.
                audio::Cues tail;
                if (analyzer.takeTail(preset, tail)) queued.append({}, tail, lastSample);
            }
            if (lastPacket && age >= idleWait) {
                analyzer.reset();
                lastPacket = 0;
            }
            queued.tryPublish(lock, shared);
        };
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        HANDLE waits[]{cancel.get(), process ? process : change, ready};
        // Activation can finish after cancellation, target exit or a change
        // of endpoint. Never announce a stale source as live.
        if (WaitForSingleObject(cancel.get(), 0) != WAIT_TIMEOUT) return E_ABORT;
        if (process && WaitForSingleObject(process, 0) != WAIT_TIMEOUT) return E_ABORT;
        if (change && WaitForSingleObject(change, 0) == WAIT_OBJECT_0) return AUDCLNT_E_DEVICE_INVALIDATED;
        hr = client->Start();
        if (FAILED(hr)) return hr;
        status(L"Live", &format);
        while (SUCCEEDED(hr)) {
            // Retry a contended handoff even if no further packets arrive.
            // Only shorten the idle probe while there is unfinished work.
            DWORD wait = idleWait;
            if (lastPacket) {
                const auto age = GetTickCount64() - lastPacket;
                wait = age >= idleWait ? 1 : idleWait - static_cast<DWORD>(age);
                if (queued.waiting()) wait = std::min(wait, 8UL);
                else if (analyzer.hasTail()) wait = std::min(wait, tailWait);
            }
            const DWORD result = WaitForMultipleObjects(3, waits, FALSE, wait);
            if (result == WAIT_OBJECT_0) break;
            if (result == WAIT_TIMEOUT) {
                // An idle endpoint can stop sending packets. Probe for device
                // invalidation too, as unplugging a pinned output can look idle.
                UINT32 next = 0;
                hr = capture->GetNextPacketSize(&next);
                if (FAILED(hr)) break;
                if (!next) {
                    idle(wait == tailWait);
                    continue;
                }
                // An event can be delayed or missed. Drain queued data now
                // instead of leaving the same packet pending on every timeout.
            }
            if (result == WAIT_FAILED) { hr = E_FAIL; break; }
            if (result == WAIT_OBJECT_0 + 1) {
                hr = AUDCLNT_E_DEVICE_INVALIDATED;
                break;
            }
            // Drain packets promptly. A fixed upper limit gives cancellation and
            // device notifications priority even if a device is backlogged.
            for (int n = 0; n < 32; ++n) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 timestamp = 0;
                hr = capture->GetBuffer(&data, &frames, &flags, nullptr, &timestamp);
                if (FAILED(hr)) break;
                if (hr == AUDCLNT_S_BUFFER_EMPTY || frames == 0) {
                    if (!n) idle(false);
                    break;
                }
                LARGE_INTEGER counter{};
                QueryPerformanceCounter(&counter);
                const auto now = static_cast<UINT64>(counter.QuadPart *
                    (10000000. / static_cast<double>(frequency.QuadPart)));
                const auto start = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || timestamp > now ? 0 : timestamp;
                const audio::PacketClock clock{start, now, GetTickCount64(), format.rate};
                const auto packetEnd = clock.at(frames);
                const bool stale = clock.received - packetEnd > 120;
                const auto nextMode = mode.load(std::memory_order_relaxed);
                if (queued.revision != nextMode) {
                    if ((nextMode & modeMask)!=static_cast<uint64_t>(preset)) analyzer.reset();
                    analyzer.setDetection(static_cast<int>((nextMode >> 3) & 3u));
                    queued = {};
                    queued.revision = nextMode;
                    preset = static_cast<int>(nextMode & modeMask);
                    current = {};
                }
                if (stale || (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) {
                    analyzer.reset();
                    queued.discontinuity();
                }
                if (!stale) {
                    audio::Cues tail;
                    if (analyzer.beginPacket(start, frames, preset, tail))
                        queued.append({}, tail, lastSample);
                    // A long packet can contain an expired onset and a fresh
                    // reversal. Keep their ages separate while processing
                    // each sample exactly once, including background audio.
                    const BYTE* samples = flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : data;
                    for (unsigned offset = 0; offset < frames;) {
                        const auto count = std::min(block, frames - offset);
                        audio::Cues peaks;
                        if (analyzer.consume(samples, count, format.type, format.stride, preset, current, peaks)) {
                            const auto end = offset + count;
                            queued.append(current, peaks, end == frames ? packetEnd : clock.at(end));
                        }
                        if (samples) samples += count * format.channels * format.stride;
                        offset += count;
                    }
                }
                hr = capture->ReleaseBuffer(frames);
                if (FAILED(hr)) break;
                lastPacket = GetTickCount64();
                lastSample = packetEnd;
                queued.tryPublish(lock, shared);
            }
        }
        client->Stop();
        return hr;
    }

    HRESULT open(const std::wstring& id, DWORD pid, HANDLE process) {
        WatchOutput watch;
        // The event passed to WASAPI must outlive the audio client.
        Handle ready(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!ready) return E_OUTOFMEMORY;
        ComPtr<IAudioClient> client;
        Format format;
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        HRESULT hr;
        if (pid) {
            // This virtual client can lack GetMixFormat. Ask explicitly for
            // stereo and never substitute the default output on failure.
            WAVEFORMATEX stereo{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 384000, 8, 32, 0};
            hr = activateApp(pid, process, cancel.get(), client);
            if (FAILED(hr)) return hr;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                    0, 0, &stereo, nullptr);
            if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT || hr == E_INVALIDARG) {
                client.Reset();
                hr = activateApp(pid, process, cancel.get(), client);
                if (FAILED(hr)) return hr;
                stereo = {WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0};
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                        0, 0, &stereo, nullptr);
            }
            if (FAILED(hr)) return hr;
            format.parse(stereo);
        } else {
            auto endpoints = enumerator();
            if (!endpoints) return AUDCLNT_E_SERVICE_NOT_RUNNING;
            ComPtr<IMMDevice> device;
            if (!watch.subscribe(endpoints.Get(), id)) return E_FAIL;
            hr = id.empty() ? endpoints->GetDefaultAudioEndpoint(eRender, eConsole, &device)
                            : endpoints->GetDevice(id.c_str(), &device);
            if (FAILED(hr)) return hr;
            if (id.empty()) {
                LPWSTR rawId = nullptr;
                hr = device->GetId(&rawId);
                if (FAILED(hr)) return hr;
                std::unique_ptr<wchar_t, FreeOnExit> resolvedId(rawId);
                if (!watch.callback->bindDefault(resolvedId.get())) return E_FAIL;
            }
            DWORD deviceState = 0;
            hr = device->GetState(&deviceState);
            if (FAILED(hr)) return hr;
            if (deviceState != DEVICE_STATE_ACTIVE) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            ComPtr<IMMEndpoint> endpoint;
            EDataFlow flow{};
            hr = device.As(&endpoint);
            if (FAILED(hr)) return hr;
            hr = endpoint->GetDataFlow(&flow);
            if (FAILED(hr)) return hr;
            if (flow != eRender) return AUDCLNT_E_WRONG_ENDPOINT_TYPE;
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
            if (FAILED(hr)) return hr;
            WAVEFORMATEX* raw = nullptr;
            hr = client->GetMixFormat(&raw);
            if (FAILED(hr)) return hr;
            std::unique_ptr<WAVEFORMATEX, FreeOnExit> mix(raw);
            if (!format.parse(*mix)) return AUDCLNT_E_UNSUPPORTED_FORMAT;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, mix.get(), nullptr);
            if (FAILED(hr)) return hr;
        }
        return stream(client.Get(), format, ready.get(),
                      watch.callback ? watch.callback->changed.get() : nullptr, process);
    }

    void run(const std::wstring& id, DWORD pid, ULONGLONG expected) {
        Apartment com;
        if (!com.ready()) return fail(L"Windows audio unavailable");
        Handle process;
        if (pid) {
            process=watchApp(pid, expected);
            if (!process) return fail(L"App unavailable. Refresh the app list.");
        }
        while (WaitForSingleObject(cancel.get(), 0) == WAIT_TIMEOUT) {
            if (process && WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
                return fail(L"App closed. Reopen it and start the radar again.");
            const HRESULT hr = open(id, pid, process.get());
            if (WaitForSingleObject(cancel.get(), 0) != WAIT_TIMEOUT) return;
            if (process && WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
                return fail(L"App closed. Reopen it and start the radar again.");
            const auto delay = audio::reconnectDelay(hr, pid != 0);
            if (!delay) return fail(errorText(hr, pid != 0));
            status(pid || delay == 150 ? L"Reconnecting…" : errorText(hr, false));
            // Retain the validated process handle across audio-service
            // restarts. An app exit must interrupt even the long retry wait.
            HANDLE waits[]{cancel.get(), process.get()};
            const auto result = WaitForMultipleObjects(process ? 2 : 1, waits, FALSE, delay);
            if (result == WAIT_OBJECT_0) return;
            if (result == WAIT_FAILED) return fail(L"Could not monitor the selected source.");
        }
    }
};

Capture::Capture() : state(std::make_unique<State>()) { state->status(L"Paused"); }
Capture::~Capture() { stop(); }

void Capture::start(std::wstring deviceId, DWORD pid, ULONGLONG expected) {
    stop();
    if ((pid == 0) != (expected == 0))
        return state->fail(L"App unavailable. Refresh the app list.");
    if (!pid && deviceId.find(L'\0') != std::wstring::npos)
        return state->fail(L"Choose a Windows playback output");
    if (!state->cancel || !ResetEvent(state->cancel.get())) return state->fail(L"Audio unavailable");
    state->status(L"Connecting…");
    try {
        state->worker = std::thread([this, id = std::move(deviceId), pid, expected] {
            state->run(id, pid, expected);
        });
    } catch (const std::system_error&) {
        state->fail(L"Could not start audio capture.");
    }
}

void Capture::stop() {
    if (state->worker.joinable()) {
        SetEvent(state->cancel.get());
        state->worker.join();
    }
    state->status(L"Paused");
}

void Capture::setMode(int mode, int detection) {
    auto choice = static_cast<uint64_t>(std::clamp(mode, 0, 4));
    if (choice==4) choice|=static_cast<uint64_t>(std::clamp(detection,0,2))<<3;
    std::lock_guard guard(state->lock);
    const auto old = state->mode.load(std::memory_order_relaxed);
    if ((old & State::settingsMask) == choice) return;
    const auto next = ((old & ~State::settingsMask) + (State::settingsMask + 1)) | choice;
    state->shared.discontinuity();
    state->shared.revision = next;
    state->mode.store(next, std::memory_order_relaxed);
}
Frame Capture::frame() { return state->read(); }

} // namespace radar
