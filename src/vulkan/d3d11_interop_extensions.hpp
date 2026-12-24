#pragma once
// Device extensions the Windows worker needs to import a D3D11 texture and
// take turns on it. Names only: ncnn's bundled Vulkan declarations cannot
// share a file with <vulkan/vulkan.h>, and both sides use this list.
#include <array>

namespace okuread::vulkan {
inline constexpr std::array<const char*, 2> kD3D11InteropExtensions{
    "VK_KHR_external_memory_win32",
    "VK_KHR_win32_keyed_mutex",
};
}
