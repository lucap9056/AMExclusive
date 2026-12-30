#include "ProcessLifetime.h"
#include "audio_v2/NativeRenderGateProxy.h"
#include "output_device/EndpointRedirect.h"
#include "output_device/OutputDeviceLog.h"
#include "output_device/SelectedEndpoint.h"

#include <windows.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <string>

namespace ammod::output_device {
namespace {

using GetDefaultAudioEndpointFn =
    HRESULT(STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, EDataFlow, ERole, IMMDevice**);

using InitializeClientFn = HRESULT(STDMETHODCALLTYPE*)(IAudioClient*, AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME,
                                                       REFERENCE_TIME, const WAVEFORMATEX*, LPCGUID);

constexpr std::size_t kGetDefaultAudioEndpointSlot = 4;
constexpr std::size_t kInitializeClientSlot = 3;

std::atomic<GetDefaultAudioEndpointFn> g_nextGetDefaultAudioEndpoint{};
std::atomic<InitializeClientFn> g_nextInitializeClient{};
std::mutex g_sharedClientMutex;
IUnknown* g_sharedClient{};        // identity only, guarded by g_sharedClientMutex
std::wstring g_sharedClientDevice; // guarded by g_sharedClientMutex
std::atomic<bool> g_loggedUnavailable{};

SelectedEndpointStore& Store() {
    static SelectedEndpointStore store;
    return store;
}

HRESULT STDMETHODCALLTYPE RedirectGetDefaultAudioEndpoint(IMMDeviceEnumerator* self, EDataFlow flow,
                                                          ERole role, IMMDevice** device) {
    const auto next = g_nextGetDefaultAudioEndpoint.load(std::memory_order_acquire);
    if (!next) return E_UNEXPECTED;
    const HRESULT result = next(self, flow, role, device);
    if (ammod::ProcessExiting() || FAILED(result) || !device || !*device) return result;
    if (flow != eRender || role == eCommunications || ammod::audio_v2::NativeProxyBypassed()) {
        return result;
    }
    const auto selected = Store().Read();
    if (selected.empty()) return result;
    if (auto* redirected = OpenActiveRenderEndpoint(self, selected)) {
        (*device)->Release();
        *device = redirected;
        Log(L"default render endpoint redirected role=" + std::to_wstring(static_cast<int>(role)) +
            L" endpoint=" + selected);
    } else if (!g_loggedUnavailable.exchange(true)) {
        Log(L"selected endpoint unavailable; keeping Windows default endpoint=" + selected);
    }
    return result;
}

// The slot is swapped rather than detoured with MinHook: upstream MinHooks the
// function the slot points at, and either install order still chains both.
bool PatchGetDefaultAudioEndpointSlot(IMMDeviceEnumerator* enumerator) {
    auto** table = *reinterpret_cast<void***>(enumerator);
    void** slot = &table[kGetDefaultAudioEndpointSlot];
    auto* replacement = reinterpret_cast<void*>(&RedirectGetDefaultAudioEndpoint);
    if (*slot == replacement) return true;
    DWORD oldProtect{};
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        Log(L"VirtualProtect on IMMDeviceEnumerator vtable failed error=" +
            std::to_wstring(GetLastError()));
        return false;
    }
    g_nextGetDefaultAudioEndpoint.store(reinterpret_cast<GetDefaultAudioEndpointFn>(*slot),
                                        std::memory_order_release);
    InterlockedExchangePointer(slot, replacement);
    DWORD ignored{};
    VirtualProtect(slot, sizeof(void*), oldProtect, &ignored);
    return true;
}

// Apple keeps the mix format of the output it opened first. After leaving the
// software pump or changing device, the real engine may reject it.
HRESULT STDMETHODCALLTYPE InitializeSharedClient(IAudioClient* self, AUDCLNT_SHAREMODE shareMode, DWORD flags,
                                                 REFERENCE_TIME duration, REFERENCE_TIME periodicity,
                                                 const WAVEFORMATEX* format, LPCGUID sessionGuid) {
    const auto next = g_nextInitializeClient.load(std::memory_order_acquire);
    if (!ammod::ProcessExiting() && shareMode == AUDCLNT_SHAREMODE_SHARED && format) {
        WAVEFORMATEX* closest{};
        const HRESULT supported = self->IsFormatSupported(shareMode, format, &closest);
        CoTaskMemFree(closest);
        if (supported != S_OK) {
            flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            Log(L"shared client uses Windows format conversion rate=" + std::to_wstring(format->nSamplesPerSec));
        }
    }
    const HRESULT result = next(self, shareMode, flags, duration, periodicity, format, sessionGuid);
    if (SUCCEEDED(result) && shareMode == AUDCLNT_SHAREMODE_SHARED) {
        std::lock_guard lock(g_sharedClientMutex);
        if (g_sharedClient == self) Store().WriteSharedOutput(g_sharedClientDevice);
    }
    return result;
}

DWORD WINAPI InstallEndpointRedirect(void*) {
    HMODULE pinned{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&InstallEndpointRedirect), &pinned);
    InitLog(L"am-exclusive-output-device-hook.log", reinterpret_cast<const void*>(&InstallEndpointRedirect));
    if (!Store().IsValid()) {
        Log(L"selected endpoint store unavailable error=" + std::to_wstring(GetLastError()));
    }
    const HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool installed{};
    for (int attempt = 0; attempt < 30 && !installed && !ammod::ProcessExiting(); ++attempt) {
        IMMDeviceEnumerator* enumerator{};
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&enumerator))) && enumerator) {
            installed = PatchGetDefaultAudioEndpointSlot(enumerator);
            enumerator->Release();
        }
        if (!installed) Sleep(1000);
    }
    if (SUCCEEDED(comInit)) CoUninitialize();
    Log(installed ? L"endpoint redirect installed" : L"endpoint redirect install failed");
    return 0;
}

const bool g_started = [] {
    if (HANDLE thread = CreateThread(nullptr, 0, InstallEndpointRedirect, nullptr, 0, nullptr)) {
        CloseHandle(thread);
        return true;
    }
    return false;
}();

} // namespace

std::wstring SelectedOutputEndpoint(void*) noexcept {
    return Store().Read();
}

std::wstring EndpointFriendlyName(const std::wstring& endpointId) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IPropertyStore> properties;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDevice(endpointId.c_str(), &device)) ||
        FAILED(device->OpenPropertyStore(STGM_READ, &properties))) return {};

    PROPVARIANT value{};
    std::wstring name;
    if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR)
        name = value.pwszVal;
    PropVariantClear(&value);
    return name;
}

void ObserveSharedClient(IUnknown* client, IMMDevice* device) noexcept {
    LPWSTR id{};
    if (SUCCEEDED(device->GetId(&id))) {
        std::lock_guard lock(g_sharedClientMutex);
        g_sharedClient = client;
        g_sharedClientDevice = id;
    }
    CoTaskMemFree(id);

    void** slot = &(*reinterpret_cast<void***>(client))[kInitializeClientSlot];
    auto* replacement = reinterpret_cast<void*>(&InitializeSharedClient);
    if (*slot == replacement) return;
    // Another vtable layout may carry a different implementation; one stored
    // original can only serve one of them.
    InitializeClientFn expected{};
    const auto original = reinterpret_cast<InitializeClientFn>(*slot);
    if (!g_nextInitializeClient.compare_exchange_strong(expected, original) && expected != original) {
        Log(L"shared client cannot be observed; IAudioClient implementation changed");
        return;
    }
    DWORD oldProtect{};
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        Log(L"VirtualProtect on IAudioClient vtable failed error=" + std::to_wstring(GetLastError()));
        return;
    }
    InterlockedExchangePointer(slot, replacement);
    DWORD ignored{};
    VirtualProtect(slot, sizeof(void*), oldProtect, &ignored);
}

IMMDevice* OpenReplacementDevice(IMMDevice* device) noexcept {
    using Microsoft::WRL::ComPtr;
    if (!g_nextGetDefaultAudioEndpoint.load(std::memory_order_acquire)) return nullptr;
    ComPtr<IMMEndpoint> endpoint;
    EDataFlow flow{};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&endpoint))) ||
        FAILED(endpoint->GetDataFlow(&flow)) || flow != eRender) return nullptr;

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> target;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &target))) return nullptr;

    LPWSTR currentId{};
    LPWSTR targetId{};
    const bool replace = SUCCEEDED(device->GetId(&currentId)) && SUCCEEDED(target->GetId(&targetId)) &&
        wcscmp(currentId, targetId) != 0;
    if (replace) Log(L"cached render endpoint replaced endpoint=" + std::wstring(targetId));
    CoTaskMemFree(currentId);
    CoTaskMemFree(targetId);
    return replace ? target.Detach() : nullptr;
}

} // namespace ammod::output_device
