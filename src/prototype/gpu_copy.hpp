#pragma once
#include <d3d11_4.h>
#include <winrt/base.h>
#include <cstdint>
#include <chrono>
#include <optional>

struct GpuCopyTiming {
    std::uint64_t bytes{};
    double gpu_ms{},completion_ms{},allocation_ms{};
    bool timestamp_valid{};
};

// GPU-resident alternative authorized by the owner's 2026-10-29 clarification.
// Copies to an app-owned texture; never stages or maps image pixels on the CPU.
// The caller must finish/unmap all prior CUDA readers before reusing the target.
class GpuCopyProbe {
public:
    explicit GpuCopyProbe(ID3D11Device* device,bool report=true);
    ~GpuCopyProbe();
    GpuCopyProbe(const GpuCopyProbe&)=delete;
    GpuCopyProbe& operator=(const GpuCopyProbe&)=delete;
    // Preparation is permitted only while no copy or CUDA reader owns the target.
    void prepare(const D3D11_TEXTURE2D_DESC& source);
    // The caller retains the OS frame, not just its texture, until a receipt.
    void submit(ID3D11Texture2D* source,bool fixture_mutex_held=false);
    [[nodiscard]] std::optional<GpuCopyTiming> poll();
    [[nodiscard]] GpuCopyTiming wait();
    [[nodiscard]] GpuCopyTiming copy(ID3D11Texture2D* source,bool fixture_mutex_held=false);
    [[nodiscard]] ID3D11Texture2D* texture() const noexcept { return texture_.get(); }
    [[nodiscard]] bool pending() const noexcept { return pending_; }
private:
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11DeviceContext4> context4_;
    winrt::com_ptr<ID3D11Texture2D> texture_;
    winrt::com_ptr<ID3D11Texture2D> source_;
    D3D11_TEXTURE2D_DESC target_{};
    winrt::com_ptr<ID3D11Fence> fence_;
    winrt::handle event_;
    std::uint64_t value_{};
    winrt::com_ptr<ID3D11Query> disjoint_,begin_,end_;
    std::chrono::steady_clock::time_point submitted_{};
    GpuCopyTiming timing_{};
    bool pending_{};
    bool report_{true};
};
