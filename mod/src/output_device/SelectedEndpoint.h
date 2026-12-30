#pragma once

#include "IpcProtocol.h"
#include "IpcTransport.h"

#include <windows.h>
#include <mmdeviceapi.h>

#include <string>
#include <string_view>

namespace ammod::output_device {

// AppleMusic.exe (UI) writes; AMPLibraryAgent.exe (hook) and the broker read. The
// section lives only while one of them holds it, so the selection resets with the app.
class SelectedEndpointStore final {
public:
    SelectedEndpointStore() {
        const auto prefix = L"Local\\AMExclusive.OutputDevice.SelectedEndpoint." + ammod::ipc::CurrentUserSid();
        mutex_ = CreateMutexW(nullptr, FALSE, (prefix + L".Lock").c_str());
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      sizeof(Shared), prefix.c_str());
        if (mapping_) {
            view_ = static_cast<Shared*>(
                MapViewOfFile(mapping_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Shared)));
        }
    }

    ~SelectedEndpointStore() {
        if (view_) UnmapViewOfFile(view_);
        if (mapping_) CloseHandle(mapping_);
        if (mutex_) CloseHandle(mutex_);
    }

    SelectedEndpointStore(const SelectedEndpointStore&) = delete;
    SelectedEndpointStore& operator=(const SelectedEndpointStore&) = delete;

    bool IsValid() const noexcept { return view_ && mutex_; }

    std::wstring Read() const { return ReadField(&Shared::endpointId); }
    bool Write(std::wstring_view endpoint) { return WriteField(&Shared::endpointId, endpoint); }

    // The device Apple's latest shared client really opened.
    std::wstring ReadSharedOutput() const { return ReadField(&Shared::sharedOutputId); }
    bool WriteSharedOutput(std::wstring_view endpoint) {
        return WriteField(&Shared::sharedOutputId, endpoint);
    }

private:
    struct Shared {
        wchar_t endpointId[ammod::ipc::kEndpointIdChars];
        wchar_t sharedOutputId[ammod::ipc::kEndpointIdChars];
    };
    using Field = wchar_t (Shared::*)[ammod::ipc::kEndpointIdChars];

    std::wstring ReadField(Field field) const {
        if (!IsValid() || !Lock()) return {};
        const auto& text = view_->*field;
        std::wstring endpoint(text, wcsnlen_s(text, std::size(text)));
        ReleaseMutex(mutex_);
        return endpoint;
    }

    bool WriteField(Field field, std::wstring_view endpoint) {
        if (!IsValid() || !Lock()) return false;
        wcsncpy_s(view_->*field, std::wstring(endpoint).c_str(), _TRUNCATE);
        ReleaseMutex(mutex_);
        return true;
    }

    bool Lock() const {
        const DWORD wait = WaitForSingleObject(mutex_, 1000);
        return wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    }

    HANDLE mutex_{};
    HANDLE mapping_{};
    Shared* view_{};
};

inline IMMDevice* OpenActiveRenderEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& id) {
    IMMDevice* device{};
    DWORD state{};
    if (SUCCEEDED(enumerator->GetDevice(id.c_str(), &device)) && device &&
        SUCCEEDED(device->GetState(&state)) && state == DEVICE_STATE_ACTIVE) {
        return device;
    }
    if (device) device->Release();
    return nullptr;
}

} // namespace ammod::output_device
