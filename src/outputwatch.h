#pragma once

#include "audio.h"
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl.h>
#include <atomic>

namespace radar::audio {
// Subscribe before resolving the default, so a switch during setup cannot
// be missed. The capture worker publishes the actual endpoint once, before
// reading its state and format. Notification callbacks never call into COM.
class OutputChange final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IMMNotificationClient> {
    const bool followDefault;
    std::wstring endpoint;
    std::atomic<bool> resolved;

    void notifyEndpoint(LPCWSTR id) {
        if (id && resolved.load(std::memory_order_acquire) &&
            CompareStringOrdinal(id, -1, endpoint.c_str(), -1, TRUE) == CSTR_EQUAL)
            SetEvent(changed.get());
    }
public:
    explicit OutputChange(const std::wstring& id)
        : followDefault(id.empty()), endpoint(id), resolved(!followDefault) {}
    AppHandle changed{CreateEventW(nullptr, FALSE, FALSE, nullptr)};

    // Only the subscribing worker may bind. Reconnection creates a new
    // callback rather than mutating a string already visible to readers.
    bool bindDefault(LPCWSTR id) {
        if (!id || !*id || resolved.load(std::memory_order_relaxed)) return false;
        endpoint = id;
        resolved.store(true, std::memory_order_release);
        return true;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (followDefault && flow == eRender && role == eConsole) SetEvent(changed.get());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD state) override {
        if (state != DEVICE_STATE_ACTIVE) notifyEndpoint(id);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) override { notifyEndpoint(id); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR id, PROPERTYKEY key) override {
        if (key == PKEY_AudioEngine_DeviceFormat || key == PKEY_AudioEndpoint_PhysicalSpeakers)
            notifyEndpoint(id);
        return S_OK;
    }
};
} // namespace radar::audio
