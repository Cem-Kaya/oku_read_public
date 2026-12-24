#pragma once
// Windows GPU-only monitor capture (WinRT Windows.Graphics.Capture) and
// D3D11 -> D3D12 shared NT-handle interop for OkuRead's DirectML worker.
//
// Invariants:
//   - No CUDA or Vulkan runtime dependency.
//   - No CPU image staging or pixel readback (GPU-to-GPU copies only).
//   - No game process interaction and no assistive/display-scaler inspection.
//   - Fail-closed with bounded waits; holds the OS WGC frame until the D3D11
//     GPU copy into an owned shared texture is proven complete by an
//     ID3D11Fence shared with D3D12.
//   - Output D3D12 storage buffers are tightly packed BGRA8 (4 * width * height
//     bytes, even when width * 4 is not 256-byte aligned) and start and end in
//     D3D12_RESOURCE_STATE_UNORDERED_ACCESS.
#ifdef _WIN32

#include "context.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>

namespace okuread::directml {

// Typed failure for Windows capture and D3D11 -> D3D12 interop.
// When thrown, any capture session, frame pool, OS frame, shared NT handle,
// and temporary D3D11/D3D12 resources have already been unwound cleanly.
struct WinCaptureError : std::runtime_error {
    enum class Stage {
        validate,
        topology,
        device_setup,
        capture_setup,
        wait_frame,
        d3d_copy,
        close_capture,
        dx_import,
        dx_copy,
    };

    Stage stage;
    long hresult{};

    WinCaptureError(const std::string& message, Stage where, long hr = 0)
        : std::runtime_error(message), stage(where), hresult(hr) {}
};

struct WinCaptureTiming {
    std::uint64_t bytes{}; // packed frame size
    std::uint64_t copy_bytes{}; // all GPU copies, including optional row compaction
    std::uint32_t width{};
    std::uint32_t height{};
    double setup_ms{};
    double capture_ms{};
    double d3d_copy_ms{};
    double d3d_gpu_copy_ms{};
    bool d3d_timestamp_valid{};
    double close_ms{};
    double dx_import_ms{};
    double dx_copy_ms{};
    double total_ms{};
    bool cross_adapter{};
    bool used_keyed_mutex{};
    bool wgc_used{};
};

// Returns timing and byte-count telemetry recorded by the most recent
// successful capture_monitor() or import_texture() call on the calling thread.
[[nodiscard]] WinCaptureTiming last_win_capture_timing() noexcept;

// Captures one whole-monitor BGRA8 frame via Windows.Graphics.Capture on the
// DXGI adapter matching ctx.device()->GetAdapterLuid() (supporting both local
// monitors and hybrid cross-GPU monitors via WGC), copies on the GPU into an
// owned shared D3D11/D3D12 texture, proves copy completion before releasing
// the OS frame, and copies/packs on the GPU into a tightly packed device-local
// D3D12 Buffer (BGRA8, 4 * width * height bytes, UAV state).
// Must not overlap concurrent queue submissions on ctx (shared DIRECT queue).
[[nodiscard]] Buffer capture_monitor(const Context& ctx,
                                     HMONITOR monitor,
                                     int width,
                                     int height,
                                     WinCaptureTiming* timing = nullptr);

// Imports a BGRA8 ID3D11Texture2D on the same DXGI adapter LUID as ctx into a
// tightly packed device-local D3D12 Buffer via D3D11 GPU copy -> shared NT
// texture + shared fence -> D3D12 GPU copy/pack. Intended for generated
// offscreen texture tests and pre-captured GPU textures; performs zero CPU
// image copies.
[[nodiscard]] Buffer import_texture(const Context& ctx,
                                    ID3D11Texture2D* texture,
                                    WinCaptureTiming* timing = nullptr);

// Optional reusable RAII capture/interop helper bound to a Context (non-static).
// Keeps the LUID-matched D3D11 device, shared fence, timestamp queries, D3D12
// command allocator/list/fence, lazy compute pack pipeline, and a bounded
// (<= 128 MiB) reusable shared NT-handle texture across calls, while never
// retaining any WGC session, frame pool, or OS frame between calls.
class WinCapturer {
public:
    explicit WinCapturer(const Context& ctx);
    ~WinCapturer();
    WinCapturer(const WinCapturer&) = delete;
    WinCapturer& operator=(const WinCapturer&) = delete;

    [[nodiscard]] Buffer capture_monitor(HMONITOR monitor, int width, int height,
                                         WinCaptureTiming* timing = nullptr,
                                         const std::function<bool()>& cancelled = {});
    [[nodiscard]] Buffer import_texture(ID3D11Texture2D* texture,
                                        WinCaptureTiming* timing = nullptr);
    void release_cached_storage() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace okuread::directml

#endif // _WIN32
