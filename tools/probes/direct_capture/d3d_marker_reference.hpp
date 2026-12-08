#pragma once
#include <d3d11_4.h>
#include <winrt/base.h>
#include <cstdint>

struct D3DMarkerStats {
    std::uint32_t samples{},mismatches{},x_min{0xffffffffU},y_min{0xffffffffU},x_end{},y_end{},canonical_sum32{},canonical_weighted32{};
};
static_assert(sizeof(D3DMarkerStats)==32);
enum class MarkerAccess { held_os_frame, owned_fixture_mutex };

// Independent research reference: directly samples the original D3D11 texture.
// Only its 32-byte numeric reduction is copied/read back. Never copies a frame.
// Owns reusable shader/counters, but retains no captured texture between calls.
class D3DMarkerReference {
public:
    explicit D3DMarkerReference(ID3D11Device* device);
    [[nodiscard]] D3DMarkerStats compare(ID3D11Texture2D* captured,unsigned generation,MarkerAccess access=MarkerAccess::held_os_frame);
private:
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11DeviceContext4> context4_;
    winrt::com_ptr<ID3D11Fence> completion_fence_;
    winrt::handle completion_event_;
    std::uint64_t completion_value_{};
    winrt::com_ptr<ID3D11ComputeShader> shader_;
    winrt::com_ptr<ID3D11Buffer> parameters_,counters_,readback_;
    winrt::com_ptr<ID3D11UnorderedAccessView> output_;
};
