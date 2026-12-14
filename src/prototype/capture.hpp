#pragma once
#include "capture_route.hpp"
#include "engine.hpp"
#include "owned_frame.hpp"
#include <okuread/display/geometry.hpp>
#include <okuread/prototype/gpu.hpp>
#include <d3d11.h>
#include <winrt/base.h>
#include <memory>
#include <array>
#include <vector>

namespace okuread::prototype {
struct Monitor {
    HMONITOR handle{};Rect desktop;CaptureRoute route;
    bool hdr{};float white_nits{80};unsigned rotation{};std::wstring name;
    std::vector<DisplayPath> paths;
    bool operator==(const Monitor&) const = default;
};
struct CaptureTiming {
    enum Stage:unsigned {item,pool,session,first_frame,copy,close,count};
    // Sub-spans inside item: adapter/CUDA device selection, and target
    // lookup or creation (support check, D3D wrapper, CreateForMonitor).
    Stage stage{item};
    double device_ms{},target_ms{};bool target_reused{},storage_reused{};
    std::array<double,count> milliseconds{};
};
// A typed failure here means that capture has unwound, the device is
// healthy, and no frame or model result has escaped.
struct CaptureFailure final:std::runtime_error {
    CaptureTiming::Stage stage;
    HRESULT code;
    CaptureFailure(const char* message,CaptureTiming::Stage where,HRESULT hr)
        :std::runtime_error(message),stage(where),code(hr){}
};
class Capture {
public:
    Capture();~Capture();
    Capture(const Capture&)=delete;Capture& operator=(const Capture&)=delete;
    std::vector<Monitor> inventory();
    std::unique_ptr<OwnedFrame> once(const Monitor& monitor,cudaStream_t stream,const Cancel& cancel,const Progress& progress={},CaptureTiming* timing=nullptr);
    std::unique_ptr<OwnedFrame> generated_test(const Monitor& monitor,cudaStream_t stream,bool fp16=false,CaptureTiming* timing=nullptr,bool readable=false);
    void release_owned_buffers();
    // Capture targets (GraphicsCaptureItem per monitor and the D3D wrapper)
    // may be kept between reads of one overlay session. A target is only a
    // description of a monitor: no frame pool, session or frame exists
    // between reads, and every read still starts a fresh session after the
    // capture barrier. Targets are dropped on any topology difference, item
    // closure or capture failure, and by release_targets().
    void prepare_targets(const std::vector<Monitor>& monitors);
    void release_targets() noexcept;
    [[nodiscard]] std::uint64_t retained_image_bytes(int cuda_device) const noexcept;
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
