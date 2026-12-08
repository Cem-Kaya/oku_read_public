#pragma once
#include "gpu_runtime.hpp"
#include <okuread/prototype/gpu.hpp>
#include <d3d11.h>
#include <winrt/base.h>
#include <memory>

namespace okuread::prototype {
struct OwnedFrameStorage;
class OwnedCopySlot;

// One closed reader set owns a mapped image. All auxiliary streams must join
// stream before destruction, as Pipeline::analyze's drain contract requires.
class OwnedFrame {
public:
    OwnedFrame(winrt::com_ptr<ID3D11Texture2D> texture,cudaStream_t stream,bool hdr,float white);
    ~OwnedFrame();
    OwnedFrame(const OwnedFrame&)=delete;OwnedFrame& operator=(const OwnedFrame&)=delete;
    [[nodiscard]] gpu::Image view() const;
    std::uint64_t copy_bytes{};double copy_gpu_ms{},copy_receipt_ms{};bool copy_timestamp_valid{};
private:
    friend class OwnedCopySlot;
    OwnedFrame(std::shared_ptr<OwnedFrameStorage> storage,cudaStream_t stream,bool hdr,float white);
    std::shared_ptr<OwnedFrameStorage> storage_;
    cudaSurfaceObject_t surface_{};cudaStream_t stream_{};
    bool hdr_{};float white_{};
};

// Control-thread-owned, single-slot GPU copy cache. No capture session or
// OS-owned frame survives in the idle cache. Registration survives only for the same
// device/size/format; map and surface views are rebuilt for every lease.
class OwnedCopySlot {
public:
    OwnedCopySlot(ID3D11Device* device,int cuda_device,std::uint64_t byte_limit);
    ~OwnedCopySlot();
    OwnedCopySlot(const OwnedCopySlot&)=delete;OwnedCopySlot& operator=(const OwnedCopySlot&)=delete;
    // Holds a COM reference to the source only until its GPU copy receipt.
    // Caller retains the OS frame until this call returns, then closes capture
    // before open(). An unread copied image must be explicitly discarded.
    void copy(ID3D11Texture2D* source);
    [[nodiscard]] std::unique_ptr<OwnedFrame> open(cudaStream_t stream,bool hdr,float white);
    void discard();
    [[nodiscard]] bool available() const noexcept;
    [[nodiscard]] std::uint64_t logical_bytes() const noexcept;
    // Positive CUDA free-memory delta across fresh allocation/registration,
    // floored at logical image bytes. Global driver accounting is not a
    // per-object VRAM query; concurrent external allocations can affect it.
    [[nodiscard]] std::uint64_t observed_resident_bytes() const noexcept;
    [[nodiscard]] std::uint64_t registrations() const noexcept;
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
