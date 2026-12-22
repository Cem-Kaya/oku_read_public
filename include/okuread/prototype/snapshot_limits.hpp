#pragma once
#include <cstdint>

// Bounds common to a worker result, the two decoders and the native UI.
// The limits on one display and on the whole snapshot are independent.
namespace okuread::snapshot_limits {
inline constexpr std::uint32_t monitors = 32;
inline constexpr int display_extent = 30720;
inline constexpr std::uint32_t words_per_display = 32768;
inline constexpr std::uint32_t recognized_words = 65536;
}
