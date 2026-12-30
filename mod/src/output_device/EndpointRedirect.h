#pragma once

#include <mmdeviceapi.h>

#include <string>

namespace ammod::output_device {

std::wstring SelectedOutputEndpoint(void* context) noexcept;
std::wstring EndpointFriendlyName(const std::wstring& endpointId);

// Tracks which device a shared client opens, and lets Windows convert a format
// the device engine does not accept.
void ObserveSharedClient(IUnknown* client, IMMDevice* device) noexcept;

// Returns an owned reference, or nullptr when the device is already current.
IMMDevice* OpenReplacementDevice(IMMDevice* device) noexcept;

} // namespace ammod::output_device
