#pragma once
// In-process refresh update contract between the broker thread and the native
// Win32 UI thread. Only bounded metadata and decoded text cross this boundary.
// Linux has no UI thread yet, so only the data contract is portable.
#include "source_lines.hpp"
#ifdef _WIN32
#include <windows.h>
#endif
#include <cstdint>
#include <optional>
#include <string>

namespace okuread::reading_fixture {
inline constexpr std::uint32_t refresh_magic = 0x3153524f; // ORS1
#ifdef _WIN32
inline constexpr UINT refresh_message = WM_APP + 131;
#endif
struct RefreshHeader {
    std::uint32_t magic{refresh_magic}, kind{}, bytes{}, reserved{};
    std::uint64_t session{}, request{};
};
static_assert(sizeof(RefreshHeader) == 32);
struct RefreshUpdate {
    RefreshHeader header;
    SourceLines source;
    unsigned recognized{}, uncertain{};
    bool transport_failed{};
    // In-process only: why a failed read failed (prototype::WorkflowFailure); 0 names no cause.
    std::uint8_t failure{};
    std::optional<text_string> document;
    unsigned document_words{}, document_lines{};
#ifdef _WIN32
    LARGE_INTEGER posted{}; // In-process QPC only; never part of either wire format.
#endif
};
} // namespace okuread::reading_fixture
