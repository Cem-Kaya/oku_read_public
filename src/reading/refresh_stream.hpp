#pragma once
// In-process refresh update contract between the broker thread and the native
// Win32 UI thread. Only bounded metadata and decoded text cross this boundary.
#include "source_lines.hpp"
#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>

namespace okuread::reading_fixture {
inline constexpr std::uint32_t refresh_magic = 0x3153524f; // ORS1
inline constexpr UINT refresh_message = WM_APP + 131;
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
    std::optional<std::wstring> document;
    unsigned document_words{}, document_lines{};
    LARGE_INTEGER posted{}; // In-process QPC only; never part of either wire format.
};
} // namespace okuread::reading_fixture
