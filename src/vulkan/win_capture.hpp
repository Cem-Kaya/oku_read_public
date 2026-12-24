#pragma once
// Windows screen frames for the Vulkan worker. Pixels never leave the GPU:
// a D3D11 copy goes into a shared NT-handle texture, which the inference
// VkDevice on the same adapter imports and copies into a packed BGRA8 buffer.
// A keyed mutex orders the two APIs. A D3D11 fence also proves the first copy
// complete before Windows gets its frame back.
#include "context.hpp"
#include "wgc_frame.hpp"
#include <cstdint>
#include <functional>
#include <memory>

namespace okuread::vulkan {

struct WinCaptureTiming {
    std::uint64_t copy_bytes{}; // both GPU copies
    double setup_ms{};
    double first_frame_ms{};
    double d3d_copy_ms{};
    double close_ms{};
    double import_ms{};
    double vulkan_copy_ms{};
};

// Throws prototype::FrameCaptureError. The context must outlive this object
// and be created with DevicePreference::capture_gpu.
class WinCapturer {
public:
    explicit WinCapturer(const Context& context);
    ~WinCapturer();
    WinCapturer(const WinCapturer&) = delete;
    WinCapturer& operator=(const WinCapturer&) = delete;

    // Starts a capture session, takes one frame and closes the session.
    [[nodiscard]] Buffer capture_monitor(HMONITOR monitor, int width, int height, WinCaptureTiming& timing,
                                         const std::function<bool()>& cancelled = {});
    // Same path for a generated BGRA8 texture on the context's adapter.
    [[nodiscard]] Buffer import_texture(ID3D11Texture2D* texture, WinCaptureTiming& timing);
    void release_cached_storage() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace okuread::vulkan
