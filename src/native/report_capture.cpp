// Report an issue: comparison screenshot on the clipboard (decision 0027).
// See report_capture.hpp for the contract. Capture uses only the documented
// Windows.Graphics.Capture monitor API. OCR frames, the worker, GDI screen
// reads and other applications' windows are never touched.
#include "report_capture.hpp"
#include "report_image.hpp"
#include "overlay_view.hpp"
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace okuread::native_ui
{
namespace
{
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using winrt::com_ptr;
using winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame;
using winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool;
using winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
using winrt::Windows::Graphics::Capture::GraphicsCaptureSession;
using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;
using winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;

// Every wait on the UI thread is bounded; exceeding one fails closed.
constexpr auto flush_bound = 1500ms, frame_bound = 3000ms, readback_bound = 2000ms;
constexpr unsigned clipboard_attempts = 10;
constexpr DWORD clipboard_retry_ms = 30;
constexpr std::size_t maximum_displays = 32;
constexpr int maximum_display_side = 32768;
// GitHub accepts images up to 10 MB. A browser may encode the DIB itself
// instead of taking our PNG, so leave room for a less compact encoder.
constexpr std::uint64_t encoded_budget = 8'000'000;
constexpr unsigned encode_attempts = 6;
constexpr std::uint32_t gap_color = 0xff3c3c3cU;   // desktop area no display covers
constexpr COLORREF band_color = RGB(0x1e, 0x1e, 0x1e), label_color = RGB(0xff, 0xff, 0xff);

struct Failed
{
    ReportCapture code;
};
[[noreturn]] void fail(ReportCapture code) { throw Failed{code}; }
void require(bool condition, ReportCapture code)
{
    if (!condition)
        fail(code);
}

// --- Preconditions --------------------------------------------------------

void check_ready(const Application &app)
{
    // Private test desktops never take screenshots or change the clipboard.
    bool receives{};
    if (!app.report_allowed || app.private_desktop ||
        !okuread::prototype::desktop_receives_input(GetThreadDesktop(GetCurrentThreadId()), receives) || !receives)
        fail(ReportCapture::private_desktop);
    require(app.reporting && app.root && IsWindowVisible(app.root) && !app.closing && !app.closing_overlay && !app.clearing_view &&
                !app.busy && !app.publishing && !app.planes_pending && !app.desktop_changing,
            ReportCapture::not_ready);
    require(!app.hooks.report_document_capturable || !app.hooks.report_document_capturable(), ReportCapture::not_ready);
    DWORD process{};
    require(GetWindowThreadProcessId(app.root, &process) == GetCurrentThreadId() && process == GetCurrentProcessId(),
            ReportCapture::not_ready);
    const auto state = app.workflow.state();
    require(state != okuread::prototype::WorkflowState::busy && state != okuread::prototype::WorkflowState::quitting,
            ReportCapture::not_ready);
    // Window and display rectangles must be physical desktop pixels.
    const auto context = GetThreadDpiAwarenessContext();
    require(AreDpiAwarenessContextsEqual(context, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) ||
                AreDpiAwarenessContextsEqual(context, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE),
            ReportCapture::dpi_unaware);
}

BOOL CALLBACK excluded_window(HWND window, LPARAM state) noexcept
{
    if (!IsWindowVisible(window))
        return TRUE;
    DWORD affinity{};
    if (GetWindowDisplayAffinity(window, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE)
        return TRUE;
    *reinterpret_cast<bool *>(state) = false;
    return FALSE;
}
// Every visible top-level window of the UI thread (controls, hints, drawing
// planes, reading hosts, settings, preparation, open menus) must be excluded.
// Display affinity is per top-level window, so child windows follow.
bool thread_windows_excluded() noexcept
{
    bool excluded = true;
    return EnumThreadWindows(GetCurrentThreadId(), excluded_window, reinterpret_cast<LPARAM>(&excluded)) && excluded;
}

// Composes every exclusion already applied before capture starts. DwmFlush
// cannot be cancelled, so it runs on its own thread and a late flush fails
// closed; the abandoned thread owns the state it touches.
bool bounded_flush(std::chrono::milliseconds bound) noexcept
{
    struct State
    {
        std::mutex mutex;
        std::condition_variable changed;
        bool done{}, flushed{};
    };
    try
    {
        auto state = std::make_shared<State>();
        std::thread([state] {
            const bool flushed = SUCCEEDED(DwmFlush());
            {
                std::lock_guard lock(state->mutex);
                state->done = true;
                state->flushed = flushed;
            }
            state->changed.notify_all();
        }).detach();
        std::unique_lock lock(state->mutex);
        return state->changed.wait_for(lock, bound, [&] { return state->done; }) && state->flushed;
    }
    catch (...)
    {
        return false;
    }
}

// --- Displays and devices -------------------------------------------------

struct Display
{
    HMONITOR handle{};
    report::Area area;
};
BOOL CALLBACK collect_display(HMONITOR monitor, HDC, LPRECT, LPARAM list) noexcept
{
    auto &displays = *reinterpret_cast<std::vector<HMONITOR> *>(list);
    if (displays.size() > maximum_displays)
        return FALSE;
    try
    {
        displays.push_back(monitor);
    }
    catch (...)
    {
        return FALSE;
    }
    return TRUE;
}
// Every enabled display of the desktop, any size, position or orientation.
std::vector<Display> enabled_displays()
{
    std::vector<HMONITOR> handles;
    require(EnumDisplayMonitors(nullptr, nullptr, collect_display, reinterpret_cast<LPARAM>(&handles)) &&
                !handles.empty() && handles.size() <= maximum_displays,
            ReportCapture::displays);
    std::vector<Display> displays;
    for (const auto handle : handles)
    {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        require(GetMonitorInfoW(handle, &info) != FALSE, ReportCapture::displays);
        const auto &r = info.rcMonitor;
        const report::Area area{r.left, r.top, r.right - r.left, r.bottom - r.top};
        require(!area.empty() && area.width <= maximum_display_side && area.height <= maximum_display_side,
                ReportCapture::displays);
        displays.push_back({handle, area});
    }
    return displays;
}

struct Device
{
    com_ptr<ID3D11Device> d3d;
    com_ptr<ID3D11DeviceContext> context;
    IDirect3DDevice capture{nullptr};
};
std::optional<Device> make_device(IDXGIAdapter *adapter)
{
    Device device;
    if (FAILED(D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.d3d.put(),
                                 nullptr, device.context.put())))
        return std::nullopt;
    // The free-threaded frame pool and this thread share the device.
    const auto multithread = device.context.try_as<ID3D11Multithread>();
    if (!multithread)
        return std::nullopt;
    (void)multithread->SetMultithreadProtected(TRUE);
    const auto dxgi = device.d3d.try_as<IDXGIDevice>();
    com_ptr<IInspectable> inspectable;
    if (!dxgi || FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put())))
        return std::nullopt;
    device.capture = inspectable.as<IDirect3DDevice>();
    return device;
}
// Prefers the adapter that scans out a display, which avoids a cross-adapter
// copy on hybrid systems. Any hardware device can capture any display, so a
// failure there falls back to the default adapter.
class Devices
{
  public:
    Device &for_display(HMONITOR monitor)
    {
        if (!factory_)
            (void)CreateDXGIFactory1(IID_PPV_ARGS(factory_.put()));
        for (UINT a = 0; factory_; ++a)
        {
            com_ptr<IDXGIAdapter1> adapter;
            if (FAILED(factory_->EnumAdapters1(a, adapter.put())))
                break;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                continue;
            for (UINT o = 0;; ++o)
            {
                com_ptr<IDXGIOutput> output;
                if (FAILED(adapter->EnumOutputs(o, output.put())))
                    break;
                DXGI_OUTPUT_DESC out{};
                if (FAILED(output->GetDesc(&out)) || out.Monitor != monitor)
                    continue;
                const auto key = (std::uint64_t(std::uint32_t(desc.AdapterLuid.HighPart)) << 32) | desc.AdapterLuid.LowPart;
                if (const auto found = adapters_.find(key); found != adapters_.end())
                    return found->second;
                if (auto device = make_device(adapter.get()))
                    return adapters_.emplace(key, std::move(*device)).first->second;
                return fallback();
            }
        }
        return fallback();
    }

  private:
    Device &fallback()
    {
        if (!fallback_)
            fallback_ = make_device(nullptr);
        require(fallback_.has_value(), ReportCapture::capture_unavailable);
        return *fallback_;
    }
    com_ptr<IDXGIFactory1> factory_;
    std::map<std::uint64_t, Device> adapters_;
    std::optional<Device> fallback_;
};

// --- Capture --------------------------------------------------------------

struct Wake
{
    HANDLE event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<bool> closed{};
    Wake() = default;
    Wake(const Wake &) = delete;
    Wake &operator=(const Wake &) = delete;
    ~Wake()
    {
        if (event)
            CloseHandle(event);
    }
};
// One display's capture. Owns the session, the frame and a CPU-readable copy.
struct Grab
{
    Display display;
    Device *device{};
    GraphicsCaptureItem item{nullptr};
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    Direct3D11CaptureFrame frame{nullptr};
    com_ptr<ID3D11Texture2D> staging;
    Direct3D11CaptureFramePool::FrameArrived_revoker arrived;
    GraphicsCaptureItem::Closed_revoker closed;
    Grab() = default;
    Grab(const Grab &) = delete;
    Grab &operator=(const Grab &) = delete;
    Grab(Grab &&) = default;
    // Stops capture. Successfully mapped staging copies are wiped in compose().
    void close() noexcept
    {
        arrived.revoke();
        closed.revoke();
        try
        {
            if (frame)
                frame.Close();
            if (session)
                session.Close();
            if (pool)
                pool.Close();
        }
        catch (...)
        {
        }
        frame = nullptr;
        session = nullptr;
        pool = nullptr;
        item = nullptr;
        staging = nullptr;
    }
    ~Grab() { close(); }
};

// Starts every display before waiting, so the frames are taken close
// together, then copies each frame into a staging texture.
void capture(std::vector<Grab> &grabs, Devices &devices)
{
    require(GraphicsCaptureSession::IsSupported(), ReportCapture::capture_unavailable);
    const auto wake = std::make_shared<Wake>();
    require(wake->event != nullptr, ReportCapture::memory);
    const auto interop = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    const bool cursor_option = winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
        L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled");
    for (auto &grab : grabs)
    {
        grab.device = &devices.for_display(grab.display.handle);
        winrt::check_hresult(interop->CreateForMonitor(grab.display.handle, winrt::guid_of<GraphicsCaptureItem>(),
                                                        winrt::put_abi(grab.item)));
        const auto size = grab.item.Size();
        require(size.Width == grab.display.area.width && size.Height == grab.display.area.height,
                ReportCapture::display_changed);
        grab.closed = grab.item.Closed(winrt::auto_revoke, [wake](auto &&, auto &&) {
            wake->closed = true;
            SetEvent(wake->event);
        });
        grab.pool = Direct3D11CaptureFramePool::CreateFreeThreaded(grab.device->capture,
                                                                   DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
        grab.arrived = grab.pool.FrameArrived(winrt::auto_revoke, [wake](auto &&, auto &&) { SetEvent(wake->event); });
        grab.session = grab.pool.CreateCaptureSession(grab.item);
        if (cursor_option)
            grab.session.IsCursorCaptureEnabled(false);
        // Windows' default capture border and consent policy stay in effect.
    }
    for (auto &grab : grabs)
        grab.session.StartCapture();
    const auto deadline = Clock::now() + frame_bound;
    for (;;)
    {
        bool all = true;
        for (auto &grab : grabs)
        {
            if (!grab.frame)
                grab.frame = grab.pool.TryGetNextFrame();
            all = all && grab.frame;
        }
        require(!wake->closed, ReportCapture::display_changed);
        if (all)
            break;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        require(left.count() > 0, ReportCapture::capture_timeout);
        require(WaitForSingleObject(wake->event, static_cast<DWORD>(std::min<long long>(left.count(), 50))) != WAIT_FAILED,
                ReportCapture::capture_unavailable);
    }
    for (auto &grab : grabs)
    {
        const auto &area = grab.display.area;
        const auto content = grab.frame.ContentSize();
        require(content.Width == area.width && content.Height == area.height, ReportCapture::display_changed);
        const auto access = grab.frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(texture.put())));
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        com_ptr<ID3D11Device> owner;
        texture->GetDevice(owner.put());
        require(owner.get() == grab.device->d3d.get() && desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
                    desc.Width >= UINT(area.width) && desc.Height >= UINT(area.height) && desc.SampleDesc.Count == 1 &&
                    desc.ArraySize >= 1,
                ReportCapture::display_changed);
        D3D11_TEXTURE2D_DESC copy{};
        copy.Width = UINT(area.width);
        copy.Height = UINT(area.height);
        copy.MipLevels = 1;
        copy.ArraySize = 1;
        copy.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        copy.SampleDesc.Count = 1;
        copy.Usage = D3D11_USAGE_STAGING;
        copy.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
        const auto created = grab.device->d3d->CreateTexture2D(&copy, nullptr, grab.staging.put());
        require(created != E_OUTOFMEMORY, ReportCapture::memory);
        require(SUCCEEDED(created), ReportCapture::readback);
        const D3D11_BOX box{0, 0, 0, UINT(area.width), UINT(area.height), 1};
        grab.device->context->CopySubresourceRegion(grab.staging.get(), 0, 0, 0, 0, texture.get(), 0, &box);
    }
}
void capture_checked(std::vector<Grab> &grabs, Devices &devices)
{
    try
    {
        capture(grabs, devices);
    }
    catch (const winrt::hresult_error &failure)
    {
        const auto code = failure.code();
        if (code == E_OUTOFMEMORY)
            fail(ReportCapture::memory);
        if (code == DXGI_ERROR_ACCESS_LOST || code == RO_E_CLOSED)
            fail(ReportCapture::display_changed);
        fail(ReportCapture::capture_unavailable);
    }
}

// --- Drawing planes -------------------------------------------------------

// One visible drawing plane: its own bitmap (premultiplied BGRA, exactly what
// UpdateLayeredWindow received), where the window is, and its visible region.
struct Layer
{
    HWND window{};
    report::PixelsIn pixels;
    report::Area at;
    std::vector<report::Area> clips;
};
std::vector<report::Area> visible_parts(HWND window, report::Area at)
{
    const report::Area whole = at;
    const auto region = CreateRectRgn(0, 0, 0, 0);
    require(region != nullptr, ReportCapture::memory);
    struct Delete
    {
        HRGN region;
        ~Delete() { DeleteObject(region); }
    } owned{region};
    const auto kind = GetWindowRgn(window, region);
    if (kind == ERROR) // No window region: the whole window shows.
        return {whole};
    if (kind == NULLREGION)
        return {};
    const auto bytes = GetRegionData(region, 0, nullptr);
    require(bytes >= sizeof(RGNDATAHEADER), ReportCapture::drawing_changed);
    std::vector<std::byte> storage(bytes);
    auto *data = reinterpret_cast<RGNDATA *>(storage.data());
    require(GetRegionData(region, bytes, data) == bytes, ReportCapture::drawing_changed);
    const auto *rects = reinterpret_cast<const RECT *>(data->Buffer);
    std::vector<report::Area> parts;
    parts.reserve(data->rdh.nCount);
    for (DWORD i = 0; i < data->rdh.nCount; ++i)
    {
        const auto &r = rects[i];
        // Region coordinates are relative to the window's top-left corner.
        const auto part = report::intersect({at.x + r.left, at.y + r.top, r.right - r.left, r.bottom - r.top}, whole);
        if (!part.empty())
            parts.push_back(part);
    }
    return parts;
}
// Owned windows always lie above their owner, so walking up from the controls
// window meets every drawing plane in z-order. Only handles are compared; no
// other window is inspected.
void order_bottom_to_top(std::vector<Layer> &layers, HWND controls)
{
    std::unordered_map<HWND, std::size_t> rank;
    for (const auto &layer : layers)
        rank.emplace(layer.window, 0);
    std::size_t next{}, found{};
    HWND window = controls;
    for (unsigned step = 0; step < 65536 && found < rank.size() && (window = GetWindow(window, GW_HWNDPREV)); ++step)
        if (const auto it = rank.find(window); it != rank.end() && !it->second)
        {
            it->second = ++next;
            ++found;
        }
    // A plane not met keeps presentation order beneath the others.
    std::stable_sort(layers.begin(), layers.end(),
                     [&](const Layer &a, const Layer &b) { return rank[a.window] < rank[b.window]; });
}
// Read right before composition, with no message dispatch in between, so the
// bitmaps and windows are those on screen.
std::vector<Layer> drawing_layers(const Application &app)
{
    std::vector<Layer> layers;
    const auto add = [&](const Application::Presentation &shown) {
        // Per-line planes reuse their bitmap for click targets after
        // publication, so no copy of the drawn pixels remains.
        for (const auto &line : shown.surfaces)
            require(!line || !line->plane || !IsWindowVisible(line->plane), ReportCapture::drawing_unsupported);
        for (const auto &visual : shown.group_surfaces)
        {
            if (!visual || !visual->plane || !IsWindowVisible(visual->plane))
                continue;
            // A plane cloaked on another virtual desktop is not on screen.
            DWORD cloaked{};
            if (SUCCEEDED(DwmGetWindowAttribute(visual->plane, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
                continue;
            const auto &bitmap = visual->bitmap;
            RECT r{};
            require(GetWindowRect(visual->plane, &r) && bitmap.pixels && r.right - r.left == bitmap.width &&
                        r.bottom - r.top == bitmap.height,
                    ReportCapture::drawing_changed);
            Layer layer;
            layer.window = visual->plane;
            layer.pixels = {reinterpret_cast<const std::uint8_t *>(bitmap.pixels), std::ptrdiff_t(bitmap.width) * 4,
                            bitmap.width, bitmap.height};
            layer.at = {r.left, r.top, bitmap.width, bitmap.height};
            layer.clips = visible_parts(visual->plane, layer.at);
            if (!layer.clips.empty())
                layers.push_back(std::move(layer));
        }
    };
    if (app.retained_view && app.retained_view != app.view.get())
        add(*app.retained_view);
    if (app.view)
        add(*app.view);
    order_bottom_to_top(layers, app.root);
    GdiFlush(); // Raster output into the DIB sections is complete.
    return layers;
}

// --- Composition ----------------------------------------------------------

// Reads one display's frame, adds it to the original panel, composites the
// drawing planes onto the same pixels and adds that to the rendered panel.
// The staging memory is zeroed before it is unmapped and released. Marks in
// `drew` each layer that drew at least one pixel on this display.
void compose(Grab &grab, const report::PanelPlan &plan, report::Image &original, report::Image &rendered,
             const std::vector<Layer> &layers, std::vector<bool> &drew)
{
    auto &context = *grab.device->context;
    const auto &area = grab.display.area;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    // This device has no swap chain. Submit pending copies before polling
    // with DO_NOT_WAIT so the timeout covers an actual GPU submission.
    context.Flush();
    const auto deadline = Clock::now() + readback_bound;
    HRESULT mapping{};
    for (;;)
    {
        mapping = context.Map(grab.staging.get(), 0, D3D11_MAP_READ_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (mapping != DXGI_ERROR_WAS_STILL_DRAWING)
            break;
        require(Clock::now() < deadline, ReportCapture::readback);
        Sleep(1);
    }
    require(SUCCEEDED(mapping) && mapped.pData && mapped.RowPitch >= UINT(area.width) * 4, ReportCapture::readback);
    struct Unmap
    {
        ID3D11DeviceContext &context;
        ID3D11Texture2D *texture;
        D3D11_MAPPED_SUBRESOURCE mapped;
        int width, height;
        ~Unmap()
        {
            for (int y = 0; y < height; ++y)
                SecureZeroMemory(static_cast<std::uint8_t *>(mapped.pData) + std::size_t(mapped.RowPitch) * y,
                                 std::size_t(width) * 4);
            context.Unmap(texture, 0);
        }
    } unmap{context, grab.staging.get(), mapped, area.width, area.height};
    // The capture is no longer needed once its pixels are mapped.
    try
    {
        grab.frame.Close();
    }
    catch (...)
    {
    }
    grab.frame = nullptr;
    const report::PixelsOut frame{static_cast<std::uint8_t *>(mapped.pData), std::ptrdiff_t(mapped.RowPitch), area.width,
                                  area.height};
    const auto place = plan.place(area);
    report::resample(frame.in(), original.out().part(place));
    bool any{};
    for (std::size_t i = 0; i < layers.size(); ++i)
        for (const auto &clip : layers[i].clips)
            if (report::blend_over(frame, area, layers[i].pixels, layers[i].at, clip))
            {
                drew[i] = true;
                any = true;
            }
    if (any)
        report::resample(frame.in(), rendered.out().part(place));
    else
        report::resample(original.out().part(place).in(), rendered.out().part(place));
}

// --- Picture, encoding and clipboard -------------------------------------

// Top-down 32-bit DIB section for the final picture, so GDI can draw the
// labels into the same pixels. Wiped before release.
class Picture
{
  public:
    Picture(int width, int height) : width_(width), height_(height)
    {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        dc_ = CreateCompatibleDC(nullptr);
        void *bits{};
        bitmap_ = dc_ ? CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        require(dc_ && bitmap_ && bits, ReportCapture::memory);
        previous_ = SelectObject(dc_, bitmap_);
        pixels_ = static_cast<std::uint8_t *>(bits);
    }
    Picture(const Picture &) = delete;
    Picture &operator=(const Picture &) = delete;
    ~Picture()
    {
        if (pixels_)
        {
            GdiFlush();
            SecureZeroMemory(pixels_, std::size_t(width_) * height_ * 4);
        }
        if (dc_ && previous_)
            SelectObject(dc_, previous_);
        if (bitmap_)
            DeleteObject(bitmap_);
        if (dc_)
            DeleteDC(dc_);
    }
    [[nodiscard]] HDC dc() const noexcept { return dc_; }
    [[nodiscard]] report::PixelsOut out() const noexcept { return {pixels_, std::ptrdiff_t(width_) * 4, width_, height_}; }

  private:
    int width_{}, height_{};
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
    std::uint8_t *pixels_{};
};

// Moveable global memory for the clipboard, wiped and freed unless the
// clipboard took ownership.
class Global
{
  public:
    Global() = default;
    explicit Global(std::size_t bytes) : handle_(GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes)), bytes_(bytes)
    {
        require(handle_ != nullptr, ReportCapture::memory);
    }
    Global(const Global &) = delete;
    Global &operator=(const Global &) = delete;
    Global(Global &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)), bytes_(other.bytes_) {}
    Global &operator=(Global &&other) noexcept
    {
        if (this != &other)
        {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
            bytes_ = other.bytes_;
        }
        return *this;
    }
    ~Global() { reset(); }
    [[nodiscard]] HGLOBAL get() const noexcept { return handle_; }
    [[nodiscard]] std::size_t size() const noexcept { return bytes_; }
    void released() noexcept { handle_ = nullptr; }
    template <class Write> void fill(Write &&write)
    {
        auto *memory = static_cast<std::uint8_t *>(GlobalLock(handle_));
        require(memory != nullptr, ReportCapture::memory);
        struct Unlock
        {
            HGLOBAL handle;
            ~Unlock() { GlobalUnlock(handle); }
        } unlock{handle_};
        write(memory);
    }

  private:
    void reset() noexcept
    {
        if (!handle_)
            return;
        if (auto *memory = GlobalLock(handle_))
        {
            SecureZeroMemory(memory, GlobalSize(handle_));
            GlobalUnlock(handle_);
        }
        GlobalFree(handle_);
        handle_ = nullptr;
    }
    HGLOBAL handle_{};
    std::size_t bytes_{};
};

void encoding(HRESULT result)
{
    if (result == E_OUTOFMEMORY)
        fail(ReportCapture::memory);
    require(SUCCEEDED(result), ReportCapture::encoding);
}
// In-memory PNG through WIC. The intermediate copies are zeroed.
Global encode_png(report::PixelsIn image)
{
    com_ptr<IWICImagingFactory> factory;
    encoding(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put())));
    com_ptr<IStream> stream;
    encoding(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    struct WipeStream
    {
        IStream *stream;
        ~WipeStream()
        {
            HGLOBAL memory{};
            if (SUCCEEDED(GetHGlobalFromStream(stream, &memory)) && memory)
                if (auto *bytes = GlobalLock(memory))
                {
                    SecureZeroMemory(bytes, GlobalSize(memory));
                    GlobalUnlock(memory);
                }
        }
    } wipe_stream{stream.get()};
    com_ptr<IWICBitmap> source;
    encoding(factory->CreateBitmapFromMemory(UINT(image.width), UINT(image.height), GUID_WICPixelFormat32bppBGR,
                                             UINT(image.pitch), UINT(image.pitch * image.height),
                                             const_cast<BYTE *>(image.base), source.put()));
    struct WipeBitmap
    {
        IWICBitmap *bitmap;
        int width, height;
        ~WipeBitmap()
        {
            const WICRect all{0, 0, width, height};
            com_ptr<IWICBitmapLock> lock;
            UINT size{};
            BYTE *data{};
            if (SUCCEEDED(bitmap->Lock(&all, WICBitmapLockWrite, lock.put())) &&
                SUCCEEDED(lock->GetDataPointer(&size, &data)) && data)
                SecureZeroMemory(data, size);
        }
    } wipe_bitmap{source.get(), image.width, image.height};
    com_ptr<IWICBitmapEncoder> encoder;
    encoding(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    encoding(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    com_ptr<IWICBitmapFrameEncode> frame;
    com_ptr<IPropertyBag2> options;
    encoding(encoder->CreateNewFrame(frame.put(), options.put()));
    if (options)
    {
        PROPBAG2 option{};
        option.pstrName = const_cast<LPOLESTR>(L"FilterOption");
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_UI1;
        value.bVal = WICPngFilterAdaptive;
        (void)options->Write(1, &option, &value); // Smaller output; the default still works.
    }
    encoding(frame->Initialize(options.get()));
    encoding(frame->SetSize(UINT(image.width), UINT(image.height)));
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR; // Opaque: no alpha channel.
    encoding(frame->SetPixelFormat(&format));
    com_ptr<IWICFormatConverter> converter;
    encoding(factory->CreateFormatConverter(converter.put()));
    encoding(converter->Initialize(source.get(), format, WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom));
    encoding(frame->WriteSource(converter.get(), nullptr));
    encoding(frame->Commit());
    encoding(encoder->Commit());
    STATSTG stat{};
    encoding(stream->Stat(&stat, STATFLAG_NONAME));
    require(stat.cbSize.QuadPart > 0 && stat.cbSize.QuadPart < (1ULL << 31), ReportCapture::encoding);
    HGLOBAL encoded{};
    encoding(GetHGlobalFromStream(stream.get(), &encoded));
    const auto bytes = static_cast<std::size_t>(stat.cbSize.QuadPart);
    require(GlobalSize(encoded) >= bytes, ReportCapture::encoding);
    Global result(bytes);
    const auto *from = static_cast<const std::uint8_t *>(GlobalLock(encoded));
    require(from != nullptr, ReportCapture::memory);
    struct Unlock
    {
        HGLOBAL handle;
        ~Unlock() { GlobalUnlock(handle); }
    } unlock{encoded};
    result.fill([&](std::uint8_t *to) { std::memcpy(to, from, bytes); });
    return result;
}
// CF_DIB: a bottom-up 32-bit BI_RGB bitmap; Windows synthesizes CF_DIBV5
// and CF_BITMAP from it for applications that ask.
Global make_dib(report::PixelsIn image)
{
    const auto row = std::size_t(image.width) * 4;
    Global result(sizeof(BITMAPINFOHEADER) + row * image.height);
    result.fill([&](std::uint8_t *memory) {
        BITMAPINFOHEADER header{};
        header.biSize = sizeof(header);
        header.biWidth = image.width;
        header.biHeight = image.height;
        header.biPlanes = 1;
        header.biBitCount = 32;
        header.biCompression = BI_RGB;
        header.biSizeImage = static_cast<DWORD>(row * image.height);
        std::memcpy(memory, &header, sizeof(header));
        auto *pixels = memory + sizeof(header);
        for (int y = 0; y < image.height; ++y)
            std::memcpy(pixels + row * (image.height - 1 - y), image.row(y), row);
    });
    return result;
}

struct Labels
{
    std::wstring original, rendered;
};
std::wstring percent(double value)
{
    const auto rounded = static_cast<long long>(value * 100.0 + 0.5);
    return std::to_wstring(std::clamp<long long>(rounded, 1, 100));
}
Labels label_text(std::size_t displays, report::Area desktop, double shown, std::size_t drawn)
{
    Labels labels;
    labels.original = L"1. Original screen, captured with OkuRead hidden\n" + std::to_wstring(displays) +
                      (displays == 1 ? L" display, " : L" displays, ") + std::to_wstring(desktop.width) + L" x " +
                      std::to_wstring(desktop.height) + L" desktop pixels, shown at " + percent(shown) + L"%";
    labels.rendered = L"2. Same screen with OkuRead text";
    if (!drawn)
        labels.rendered += L"\n(no OkuRead text was showing)";
    return labels;
}

struct Encoded
{
    std::unique_ptr<Picture> picture;
    Global png;
};
// Lays out both panels at `factor` of their planned size with a label band
// above each, then encodes the picture as PNG.
Encoded build(const report::Image &original, const report::Image &rendered, double factor, const Labels &labels)
{
    const int width = std::max(1, static_cast<int>(original.width() * factor));
    const int height = std::max(1, static_cast<int>(original.height() * factor));
    const int text = 24, padding = text / 2;
    const auto font = CreateFontW(-text, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    require(font != nullptr, ReportCapture::memory);
    struct LabelFont
    {
        HFONT font;
        ~LabelFont() { DeleteObject(font); }
    } owned_font{font};
    const auto measure = [&](HDC dc, const std::wstring &value) {
        RECT box{0, 0, std::max(1, width - 2 * padding), 0};
        DrawTextW(dc, value.c_str(), -1, &box, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_LEFT | DT_TOP);
        return static_cast<int>(box.bottom - box.top);
    };
    int band{};
    {
        const auto dc = CreateCompatibleDC(nullptr);
        require(dc != nullptr, ReportCapture::memory);
        const auto previous = SelectObject(dc, font);
        band = std::max(measure(dc, labels.original), measure(dc, labels.rendered)) + 2 * padding;
        SelectObject(dc, previous);
        DeleteDC(dc);
    }
    band = std::clamp(band, text + 2 * padding, 8 * text + 2 * padding);
    const auto layout = report::stack(width, height, band);
    Encoded result;
    result.picture = std::make_unique<Picture>(layout.width, layout.height);
    const auto dc = result.picture->dc();
    const auto brush = CreateSolidBrush(band_color);
    require(brush != nullptr, ReportCapture::memory);
    const auto previous_font = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, label_color);
    for (const auto &[area, value] : {std::pair{layout.original_label, &labels.original},
                                      std::pair{layout.rendered_label, &labels.rendered}})
    {
        RECT fill{area.x, area.y, static_cast<LONG>(area.right()), static_cast<LONG>(area.bottom())};
        FillRect(dc, &fill, brush);
        RECT box{area.x + padding, area.y + padding, static_cast<LONG>(area.right()) - padding,
                 static_cast<LONG>(area.bottom()) - padding};
        DrawTextW(dc, value->c_str(), -1, &box, DT_WORDBREAK | DT_NOPREFIX | DT_LEFT | DT_TOP | DT_END_ELLIPSIS);
    }
    SelectObject(dc, previous_font);
    DeleteObject(brush);
    GdiFlush();
    const auto pixels = result.picture->out();
    for (const auto &area : {layout.original_label, layout.rendered_label})
        for (int y = area.y; y < area.bottom(); ++y)
        {
            auto *row = pixels.row(y);
            for (int x = 0; x < area.width; ++x)
                row[x] |= 0xff000000U; // GDI text leaves alpha at zero.
        }
    report::resample(original.in(), pixels.part(layout.original));
    report::resample(rendered.in(), pixels.part(layout.rendered));
    result.png = encode_png(pixels.in());
    return result;
}

// Replaces the clipboard with the picture. The exclusion markers go in first
// in the same open session, so history, cloud clipboard and monitoring
// applications skip the content when it is published at CloseClipboard. On
// any failure the clipboard is emptied rather than left with part of it.
void publish(HWND owner, Global &png, Global &dib)
{
    bool open{};
    for (unsigned attempt = 0; attempt < clipboard_attempts && !(open = OpenClipboard(owner) != FALSE); ++attempt)
        Sleep(clipboard_retry_ms);
    require(open, ReportCapture::clipboard);
    bool written = EmptyClipboard() != FALSE;
    const auto put = [&](UINT format, Global &data) {
        if (!written || !format || !data.get() || !SetClipboardData(format, data.get()))
            return false;
        data.released(); // The clipboard owns it now.
        return true;
    };
    const auto marker = [&](const wchar_t *name) {
        Global value(sizeof(DWORD));
        value.fill([](std::uint8_t *memory) { std::memset(memory, 0, sizeof(DWORD)); });
        return put(RegisterClipboardFormatW(name), value);
    };
    try
    {
        written = marker(L"ExcludeClipboardContentFromMonitorProcessing") && marker(L"CanIncludeInClipboardHistory") &&
                  marker(L"CanUploadToCloudClipboard");
        written = written && put(RegisterClipboardFormatW(L"PNG"), png) && put(CF_DIB, dib);
    }
    catch (...)
    {
        written = false;
    }
    if (!written)
        (void)EmptyClipboard();
    const bool closed = CloseClipboard() != FALSE;
    require(written && closed, ReportCapture::clipboard);
}

ReportCapture run(Application &app)
{
    check_ready(app);
    // The controls already use OLE on this STA. Balance just the additional
    // Windows Runtime initialization after all capture objects are released.
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    struct Apartment
    {
        ~Apartment() { winrt::uninit_apartment(); }
    } apartment;
    require(thread_windows_excluded(), ReportCapture::not_excluded);
    auto &exposure = native_app::capture_exposure();
    const auto seen = exposure.current();
    require(bounded_flush(flush_bound), ReportCapture::composition_pending);

    const auto displays = enabled_displays();
    std::vector<report::Area> areas;
    for (const auto &display : displays)
        areas.push_back(display.area);
    const auto plan = report::plan_panel(areas);
    require(plan.has_value(), ReportCapture::displays);

    report::Image original(plan->width, plan->height, gap_color), rendered(plan->width, plan->height, gap_color);
    std::size_t drawn{};
    {
        Devices devices;
        std::vector<Grab> grabs(displays.size());
        for (std::size_t i = 0; i < displays.size(); ++i)
            grabs[i].display = displays[i];
        capture_checked(grabs, devices);
        // WinRT calls on this thread may have dispatched messages: confirm
        // that no read began and no OkuRead window could have been composed
        // without exclusion since the flush.
        check_ready(app);
        require(exposure.current() == seen && thread_windows_excluded(), ReportCapture::exposure_changed);
        // From here to the end of composition nothing dispatches messages.
        const auto layers = drawing_layers(app);
        std::vector<bool> drew(layers.size());
        for (auto &grab : grabs)
        {
            compose(grab, *plan, original, rendered, layers, drew);
            grab.close();
        }
        drawn = static_cast<std::size_t>(std::count(drew.begin(), drew.end(), true));
    }

    double factor = 1.0;
    for (unsigned attempt = 0; attempt < encode_attempts; ++attempt)
    {
        const auto labels = label_text(displays.size(), plan->desktop, plan->scale() * factor, drawn);
        auto encoded = build(original, rendered, factor, labels);
        if (encoded.png.size() <= encoded_budget)
        {
            original.wipe();
            rendered.wipe();
            auto dib = make_dib(encoded.picture->out().in());
            encoded.picture.reset();
            check_ready(app);
            require(exposure.current() == seen && thread_windows_excluded(), ReportCapture::exposure_changed);
            publish(app.root, encoded.png, dib);
            return ReportCapture::copied;
        }
        const auto next = report::shrink(factor, encoded.png.size(), encoded_budget);
        require(next.has_value(), ReportCapture::too_large);
        factor = *next;
    }
    fail(ReportCapture::too_large);
}
} // namespace

ReportCapture copy_report_screenshots(Application &app) noexcept
{
    auto result = ReportCapture::unexpected;
    try
    {
        result = run(app);
    }
    catch (const Failed &failure)
    {
        result = failure.code;
    }
    catch (const std::bad_alloc &)
    {
        result = ReportCapture::memory;
    }
    catch (const winrt::hresult_error &failure)
    {
        result = failure.code() == E_OUTOFMEMORY ? ReportCapture::memory : ReportCapture::unexpected;
    }
    catch (...)
    {
        result = ReportCapture::unexpected;
    }
    if (app.root && IsWindow(app.root))
        SetPropW(app.root, L"OkuRead.Report.CaptureResult",
                 reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(static_cast<unsigned>(result))));
    return result;
}

} // namespace okuread::native_ui
