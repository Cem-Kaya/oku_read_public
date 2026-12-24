#pragma once
#include <string_view>

namespace okuread::vulkan {
// Default Linux fixture manifest for FP32 weights converted from the four pinned ONNX graphs.
inline constexpr std::string_view kManifestSha256 = "b1c5f6dbe0e97c9c2163d190a3337fa470c175681f9fb64d74b87e2c6350e060";
}
