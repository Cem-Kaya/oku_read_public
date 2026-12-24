#include "capture.hpp"
#include "ocr_pipeline.hpp"
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <chrono>

namespace okuread::cpu {
namespace {
using namespace winrt;
namespace capture = winrt::Windows::Graphics::Capture;
namespace graphics = winrt::Windows::Graphics::DirectX;
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
struct Device {
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> queue;
    explicit Device(bool software=false) {
        auto create=[&](D3D_DRIVER_TYPE type) {
            device=nullptr;
            queue=nullptr;
            return D3D11CreateDevice(nullptr,type,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,queue.put());
        };
        if (software || FAILED(create(D3D_DRIVER_TYPE_HARDWARE)))
            check_hresult(create(D3D_DRIVER_TYPE_WARP));
    }

    Buffer copy(const Context& ctx, ID3D11Texture2D* frame, int w, int h, CopyTiming& timing) const {
        const auto begin=Clock::now();
        D3D11_TEXTURE2D_DESC desc{};
        frame->GetDesc(&desc);
        if (w<1 || h<1 || desc.Width!=UINT(w) || desc.Height!=UINT(h) ||
            desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM || desc.SampleDesc.Count!=1 ||
            desc.ArraySize!=1 || desc.MipLevels!=1)
            throw std::runtime_error("Unexpected CPU capture surface");
        desc.BindFlags=0;
        desc.MiscFlags=0;
        desc.Usage=D3D11_USAGE_STAGING;
        desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
        com_ptr<ID3D11Texture2D> staging;
        check_hresult(device->CreateTexture2D(&desc,nullptr,staging.put()));
        const std::size_t pitch=4ULL*w;
        Buffer result=ctx.create_storage_buffer(pitch*h);
        // Map waits for completion while the caller still holds the WGC frame.
        queue->CopyResource(staging.get(),frame);
        D3D11_MAPPED_SUBRESOURCE view{};
        check_hresult(queue->Map(staging.get(),0,D3D11_MAP_READ_WRITE,0,&view));
        const bool valid=view.RowPitch>=pitch;
        if (valid) {
            for (int y=0;y<h;++y) {
                auto* row=static_cast<std::byte*>(view.pData)+std::size_t(y)*view.RowPitch;
                std::memcpy(result.handle()+std::size_t(y)*w,row,pitch);
                SecureZeroMemory(row,pitch);
            }
        }
        queue->Unmap(staging.get(),0);
        if (!valid) throw std::runtime_error("Invalid CPU readback pitch");
        timing.bytes=pitch*h;
        timing.readback_ms=elapsed(begin);
        return result;
    }
};
struct Session {
    capture::Direct3D11CaptureFramePool pool{nullptr};
    capture::GraphicsCaptureSession session{nullptr};
    capture::Direct3D11CaptureFrame frame{nullptr};
    ~Session() {
        try { if (frame) frame.Close(); } catch (...) {}
        try { if (session) session.Close(); } catch (...) {}
        try { if (pool) pool.Close(); } catch (...) {}
    }
};
}

bool Capture::supported() {
    if (!capture::GraphicsCaptureSession::IsSupported()) return false;
    Device test;
    return bool(test.device);
}

Buffer Capture::read(HMONITOR monitor, int w, int h, CopyTiming& timing,
                     const std::function<bool()>& cancelled) const {
    const auto start=Clock::now();
    Device d;
    auto dxgi=d.device.as<IDXGIDevice>();
    winrt::com_ptr<IInspectable> inspectable;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),inspectable.put()));
    auto device=inspectable.as<graphics::Direct3D11::IDirect3DDevice>();
    const auto factory=winrt::get_activation_factory<capture::GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
    capture::GraphicsCaptureItem item{nullptr};
    winrt::check_hresult(factory->CreateForMonitor(monitor,winrt::guid_of<capture::GraphicsCaptureItem>(),winrt::put_abi(item)));
    const auto size=item.Size();
    if (size.Width!=w || size.Height!=h) throw DisplayChanged("Display changed");
    Session held;
    held.pool=capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
        device,graphics::DirectXPixelFormat::B8G8R8A8UIntNormalized,2,size);
    held.session=held.pool.CreateCaptureSession(item);
    if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
        L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled"))
        held.session.IsCursorCaptureEnabled(false);
    if (cancelled()) throw gpu_ocr::OcrCancelled();
    held.session.StartCapture();
    while (!(held.frame=held.pool.TryGetNextFrame())) {
        if (cancelled()) throw gpu_ocr::OcrCancelled();
        if (elapsed(start)>5000) throw MissingFrame("Frame unavailable");
        Sleep(2);
    }
    const auto content=held.frame.ContentSize();
    if (content.Width!=w || content.Height!=h) throw DisplayChanged("Display changed");
    auto access=held.frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),texture.put_void()));
    timing.capture_ms=elapsed(start);
    return d.copy(context_,texture.get(),w,h,timing);
}

#ifndef OKUREAD_INSTALLED_LAYOUT
Buffer Capture::generated(const void* bgra, int w, int h, CopyTiming& timing) const {
    Device d(true);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=w; desc.Height=h; desc.ArraySize=1; desc.MipLevels=1;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count=1;
    desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{bgra,UINT(4*w),0};
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::check_hresult(d.device->CreateTexture2D(&desc,&data,texture.put()));
    return d.copy(context_,texture.get(),w,h,timing);
}
#endif
}
