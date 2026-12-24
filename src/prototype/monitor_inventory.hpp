#pragma once
#include "capture_route.hpp"
#include <okuread/display/geometry.hpp>
#include <windows.h>
#include <vector>

namespace okuread::prototype {
struct Monitor {
    HMONITOR handle{};Rect desktop;CaptureRoute route;
    bool hdr{};float white_nits{80};unsigned rotation{};std::wstring name;
    std::vector<DisplayPath> paths;
    bool operator==(const Monitor&) const = default;
};

// A complete, unbound inventory. Both workers verify the same source/target
// identities, rotations, colour metadata and desktop coordinates after OCR.
[[nodiscard]] std::vector<Monitor> monitor_inventory();
[[nodiscard]] std::uint64_t adapter_key(LUID id) noexcept;
}
