#pragma once
// One Windows.Graphics.Capture frame of a whole monitor, for any GPU backend.
// Follows the DirectML worker's session policy (src/directml/win_capture.cpp).
// The caller supplies the D3D11 device and copies the frame on the GPU.
//
//   - Nothing starts before capture_frame, and no session, frame pool or OS
//     frame outlives it, including when it throws.
//   - Waits are bounded and observe cancellation.
//   - The cursor is excluded. Windows' capture border and consent stay in effect.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

namespace okuread::prototype {

// Everything the failed step held has been released when this is thrown.
struct FrameCaptureError : std::runtime_error {
    enum class Stage {
        validate,
        topology,
        device_setup,
        capture_setup,
        wait_frame,
        frame_copy,    // D3D11 copy into the shared texture
        close_capture,
        gpu_import,    // sharing the texture with the inference device
        gpu_copy,      // copy on the inference device
    };
    Stage stage;
    long hresult{};
    FrameCaptureError(const std::string& message, Stage where, long hr = 0)
        : std::runtime_error(message), stage(where), hresult(hr) {}
};

inline void check_capture(HRESULT hr, const char* operation, FrameCaptureError::Stage stage) {
    if (FAILED(hr)) throw FrameCaptureError(std::string(operation) + " failed.", stage, hr);
}

struct FrameCaptureTiming {
    double first_frame_ms{};
    double close_ms{};
};

namespace wgc_detail {
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;
using Clock = std::chrono::steady_clock;

inline double elapsed_ms(Clock::time_point start) noexcept {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

// Shared with callbacks that Windows may still be running after revocation.
struct Wake {
    winrt::handle event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<bool> closed{};
};

struct Session {
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    wgc::Direct3D11CaptureFrame frame{nullptr};

    ~Session() { (void)close(); }
    // Every object is closed even when an earlier one fails.
    HRESULT close() noexcept {
        HRESULT result = S_OK;
        const auto end = [&](auto& object) noexcept {
            if (!object) return;
            try {
                object.Close();
            } catch (...) {
                result = winrt::to_hresult();
            }
            object = nullptr;
        };
        end(frame);
        end(session);
        end(pool);
        return result;
    }
};
} // namespace wgc_detail

// Waits for the monitor's first frame and passes its BGRA8 texture, which
// belongs to device, to copy. copy must prove its GPU work complete before it
// returns: Windows reuses the texture afterwards.
inline FrameCaptureTiming capture_frame(ID3D11Device* device, HMONITOR monitor, int width, int height,
                                        const std::function<bool()>& cancelled,
                                        const std::function<void(ID3D11Texture2D*)>& copy) {
    using namespace wgc_detail;
    using Stage = FrameCaptureError::Stage;
    constexpr double frame_timeout_ms = 5000;
    const auto start = Clock::now();
    const auto expect_size = [&](int w, int h) {
        if (w != width || h != height)
            throw FrameCaptureError("The monitor size changed during capture.", Stage::topology);
    };
    const auto check_cancelled = [&] {
        if (cancelled && cancelled()) throw FrameCaptureError("Capture cancelled.", Stage::wait_frame, E_ABORT);
    };

    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!device || !monitor || !GetMonitorInfoW(monitor, &info))
        throw FrameCaptureError("The monitor is unavailable.", Stage::topology);
    expect_size(info.rcMonitor.right - info.rcMonitor.left, info.rcMonitor.bottom - info.rcMonitor.top);

    try {
        if (!wgc::GraphicsCaptureSession::IsSupported())
            throw FrameCaptureError("Windows.Graphics.Capture is unavailable.", Stage::capture_setup, E_NOTIMPL);
        winrt::com_ptr<IDXGIDevice> dxgi;
        check_capture(device->QueryInterface(__uuidof(IDXGIDevice), dxgi.put_void()), "IDXGIDevice",
                      Stage::capture_setup);
        winrt::com_ptr<::IInspectable> inspectable;
        check_capture(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()),
                      "CreateDirect3D11DeviceFromDXGIDevice", Stage::capture_setup);
        const auto direct3d = inspectable.as<wgd::Direct3D11::IDirect3DDevice>();

        const auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        check_capture(interop->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                winrt::put_abi(item)),
                      "CreateForMonitor", Stage::capture_setup);
        const auto size = item.Size();
        expect_size(size.Width, size.Height);

        const auto wake = std::make_shared<Wake>();
        if (!wake->event)
            throw FrameCaptureError("CreateEvent failed.", Stage::capture_setup, HRESULT_FROM_WIN32(GetLastError()));
        Session held;
        held.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            direct3d, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
        auto arrived = held.pool.FrameArrived(winrt::auto_revoke,
                                              [wake](auto&&, auto&&) { SetEvent(wake->event.get()); });
        auto closed = item.Closed(winrt::auto_revoke, [wake](auto&&, auto&&) {
            wake->closed = true;
            SetEvent(wake->event.get());
        });
        held.session = held.pool.CreateCaptureSession(item);
        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled"))
            held.session.IsCursorCaptureEnabled(false);
        check_cancelled();
        held.session.StartCapture();

        const auto wait = Clock::now();
        while (!(held.frame = held.pool.TryGetNextFrame())) {
            check_cancelled();
            if (wake->closed)
                throw FrameCaptureError("The monitor closed before a frame arrived.", Stage::wait_frame, RO_E_CLOSED);
            if (elapsed_ms(wait) >= frame_timeout_ms)
                throw FrameCaptureError("No monitor frame arrived.", Stage::wait_frame,
                                        HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            // Short waits keep cancellation prompt on a still screen.
            if (WaitForSingleObject(wake->event.get(), 50) == WAIT_FAILED)
                throw FrameCaptureError("Waiting for a monitor frame failed.", Stage::wait_frame,
                                        HRESULT_FROM_WIN32(GetLastError()));
        }
        check_cancelled();
        FrameCaptureTiming timing;
        timing.first_frame_ms = elapsed_ms(start);

        const auto content = held.frame.ContentSize();
        expect_size(content.Width, content.Height);
        {
            const auto access =
                held.frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            winrt::com_ptr<ID3D11Texture2D> texture;
            check_capture(access->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()), "Frame texture",
                          Stage::wait_frame);
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            expect_size(static_cast<int>(desc.Width), static_cast<int>(desc.Height));
            winrt::com_ptr<ID3D11Device> owner;
            texture->GetDevice(owner.put());
            if (owner.get() != device)
                throw FrameCaptureError("The frame belongs to another device.", Stage::wait_frame,
                                        DXGI_ERROR_UNSUPPORTED);
            copy(texture.get());
        }
        const auto closing = Clock::now();
        arrived.revoke();
        closed.revoke();
        check_capture(held.close(), "Closing the capture session", Stage::close_capture);
        timing.close_ms = elapsed_ms(closing);
        return timing;
    } catch (const winrt::hresult_error& error) {
        throw FrameCaptureError("Windows.Graphics.Capture failed.", Stage::capture_setup, error.code());
    }
}

} // namespace okuread::prototype
