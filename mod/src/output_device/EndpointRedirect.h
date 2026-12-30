#pragma once

#include <string>

namespace ammod::output_device {

std::wstring SelectedOutputEndpoint(void* context) noexcept;
std::wstring EndpointFriendlyName(const std::wstring& endpointId);

} // namespace ammod::output_device
