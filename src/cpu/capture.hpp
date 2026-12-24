#pragma once
#include "context.hpp"
#include <windows.h>
#include <functional>

namespace okuread::cpu {
struct MissingFrame : std::runtime_error { using std::runtime_error::runtime_error; };
struct DisplayChanged : std::runtime_error { using std::runtime_error::runtime_error; };
struct CopyTiming {
    std::uint64_t bytes{};
    double capture_ms{}, readback_ms{};
};

// Only the CPU worker maps capture textures. The returned packed buffer is
// cleared at the end of this monitor's analysis, even on cancellation.
class Capture {
    const Context& context_;
public:
    explicit Capture(const Context& context) : context_(context) {}
    static bool supported();
    Buffer read(HMONITOR monitor, int width, int height, CopyTiming& timing,
                const std::function<bool()>& cancelled) const;
    Buffer generated(const void* bgra, int width, int height, CopyTiming& timing) const;
};
}
