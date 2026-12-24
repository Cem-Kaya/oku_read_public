#ifdef _WIN32

#include "win_capture.hpp"

#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <roapi.h>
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
#include <cstring>
#include <format>
#include <utility>

namespace okuread::directml {
namespace {

using Clock = std::chrono::steady_clock;
using winrt::com_ptr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;
namespace wgd11 = winrt::Windows::Graphics::DirectX::Direct3D11;

static_assert(sizeof(LUID) == 8, "Win32 LUID must be 8 bytes.");

constexpr std::uint32_t kMaxDimension = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
constexpr std::uint32_t kFrameWaitTimeoutMs = 5000u;
constexpr std::uint32_t kSyncTimeoutMs = 5000u;
constexpr std::uint64_t kCachedSharedTextureLimitBytes = 128ULL * 1024ULL * 1024ULL;

// Single-dispatch SM 5.0 compute shader used when width * 4 is not a multiple
// of D3D12_TEXTURE_DATA_PITCH_ALIGNMENT (256 bytes). Reads BGRA8_UNORM texels
// directly via Texture2D::Load and writes tightly packed BGRA8 uint32 words
// into the destination RWByteAddressBuffer (UAV), avoiding per-row D3D12 copy
// commands and intermediate padded buffers.
constexpr char kPackBgraHlsl[] = R"(
cbuffer Params : register(b0) {
    uint g_width;
    uint g_height;
};
Texture2D<float4> g_src : register(t0);
RWByteAddressBuffer g_dst : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= g_width || dtid.y >= g_height) return;
    float4 c = g_src.Load(int3((int)dtid.x, (int)dtid.y, 0));
    uint b = (uint)(saturate(c.b) * 255.0f + 0.5f);
    uint g = (uint)(saturate(c.g) * 255.0f + 0.5f);
    uint r = (uint)(saturate(c.r) * 255.0f + 0.5f);
    uint a = (uint)(saturate(c.a) * 255.0f + 0.5f);
    uint packed = b | (g << 8) | (r << 16) | (a << 24);
    g_dst.Store((dtid.y * g_width + dtid.x) * 4u, packed);
}
)";

thread_local WinCaptureTiming g_last_timing{};

double elapsed_ms(Clock::time_point start) noexcept {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

bool luid_equal(LUID a, LUID b) noexcept {
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

std::string format_luid(LUID luid) {
    return std::format("{:08X}:{:08X}",
                       static_cast<std::uint32_t>(luid.HighPart),
                       static_cast<std::uint32_t>(luid.LowPart));
}

[[noreturn]] void throw_hr(const char* operation, HRESULT hr, WinCaptureError::Stage stage) {
    throw WinCaptureError(
        std::format("{} failed (HRESULT=0x{:08X}).", operation, static_cast<std::uint32_t>(hr)),
        stage, static_cast<long>(hr));
}

void check_hr(HRESULT hr, const char* operation, WinCaptureError::Stage stage) {
    if (FAILED(hr)) {
        throw_hr(operation, hr, stage);
    }
}

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) noexcept : handle_(h) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(UniqueHandle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    [[nodiscard]] HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] HANDLE* put() noexcept {
        reset();
        return &handle_;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }
    void reset() noexcept {
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
        handle_ = nullptr;
    }

private:
    HANDLE handle_{nullptr};
};

class UniqueModule {
public:
    UniqueModule() = default;
    explicit UniqueModule(HMODULE mod) noexcept : mod_(mod) {}
    ~UniqueModule() { reset(); }
    UniqueModule(UniqueModule&& other) noexcept : mod_(std::exchange(other.mod_, nullptr)) {}
    UniqueModule& operator=(UniqueModule&& other) noexcept {
        if (this != &other) {
            reset();
            mod_ = std::exchange(other.mod_, nullptr);
        }
        return *this;
    }
    UniqueModule(const UniqueModule&) = delete;
    UniqueModule& operator=(const UniqueModule&) = delete;

    [[nodiscard]] HMODULE get() const noexcept { return mod_; }
    [[nodiscard]] explicit operator bool() const noexcept { return mod_ != nullptr; }
    void reset() noexcept {
        if (mod_ != nullptr) {
            FreeLibrary(mod_);
            mod_ = nullptr;
        }
    }

private:
    HMODULE mod_{nullptr};
};

class ScopedRoInit {
public:
    ScopedRoInit() {
        const HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            should_uninit_ = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            // Caller thread already initialized COM (e.g. STA); WGC free-threaded pool still works.
            should_uninit_ = false;
        } else {
            throw_hr("RoInitialize", hr, WinCaptureError::Stage::device_setup);
        }
    }
    ~ScopedRoInit() {
        if (should_uninit_) {
            RoUninitialize();
        }
    }
    ScopedRoInit(const ScopedRoInit&) = delete;
    ScopedRoInit& operator=(const ScopedRoInit&) = delete;

private:
    bool should_uninit_{false};
};

struct WakeEvent {
    UniqueHandle event;
    std::atomic<bool> closed{false};
    WakeEvent() : event(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (!event) {
            throw_hr("CreateEventW(capture_wake)", HRESULT_FROM_WIN32(GetLastError()),
                     WinCaptureError::Stage::capture_setup);
        }
    }
};

struct ScopedWgcClose {
    wgc::Direct3D11CaptureFrame frame{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};

    void close() noexcept {
        try {
            if (frame) {
                frame.Close();
                frame = nullptr;
            }
            if (session) {
                session.Close();
                session = nullptr;
            }
            if (pool) {
                pool.Close();
                pool = nullptr;
            }
        } catch (...) {
            // Do not allow WinRT teardown errors to escape noexcept unwind.
            frame = nullptr;
            session = nullptr;
            pool = nullptr;
        }
    }
    ~ScopedWgcClose() { close(); }
};

D3D12_RESOURCE_BARRIER make_transition_barrier(ID3D12Resource* resource,
                                               D3D12_RESOURCE_STATES before,
                                               D3D12_RESOURCE_STATES after) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

D3D12_RESOURCE_BARRIER make_uav_barrier(ID3D12Resource* resource) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.UAV.pResource = resource;
    return b;
}

LUID validate_context_for_win_capture(const Context& ctx) {
    if (!ctx.device() || !ctx.queue()) {
        throw WinCaptureError("DirectML D3D12 Context is not initialized.",
                              WinCaptureError::Stage::validate);
    }
    const HRESULT removed = ctx.device()->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        throw_hr("ID3D12Device::GetDeviceRemovedReason", removed, WinCaptureError::Stage::validate);
    }
    const D3D12_COMMAND_QUEUE_DESC qdesc = ctx.queue()->GetDesc();
    if (qdesc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        throw WinCaptureError(
            "DirectML D3D12 Context queue must be D3D12_COMMAND_LIST_TYPE_DIRECT.",
            WinCaptureError::Stage::validate);
    }
    const LUID luid = ctx.device()->GetAdapterLuid();
    if (luid.LowPart == 0 && luid.HighPart == 0) {
        throw WinCaptureError("DirectML D3D12 device returned an invalid zero adapter LUID.",
                              WinCaptureError::Stage::validate);
    }
    return luid;
}

void validate_dimensions(std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0 || width > kMaxDimension || height > kMaxDimension) {
        throw WinCaptureError(
            std::format("Capture dimensions {}x{} are out of valid bounds (1..{}).",
                        width, height, kMaxDimension),
            WinCaptureError::Stage::validate);
    }
}

com_ptr<IDXGIAdapter1> find_matching_dxgi_adapter(IDXGIFactory1* factory, LUID target_luid) {
    for (UINT i = 0;; ++i) {
        com_ptr<IDXGIAdapter1> adapter;
        const HRESULT hr = factory->EnumAdapters1(i, adapter.put());
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        check_hr(hr, "IDXGIFactory1::EnumAdapters1", WinCaptureError::Stage::device_setup);
        DXGI_ADAPTER_DESC1 desc{};
        check_hr(adapter->GetDesc1(&desc), "IDXGIAdapter1::GetDesc1", WinCaptureError::Stage::device_setup);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;
        if (luid_equal(desc.AdapterLuid, target_luid)) {
            return adapter;
        }
    }
    throw WinCaptureError(
        std::format("No hardware DXGI adapter matches D3D12 device LUID {}.", format_luid(target_luid)),
        WinCaptureError::Stage::device_setup);
}

bool adapter_owns_monitor(IDXGIAdapter1* adapter, HMONITOR monitor) noexcept {
    if (!adapter || !monitor) return false;
    for (UINT i = 0;; ++i) {
        com_ptr<IDXGIOutput> output;
        if (adapter->EnumOutputs(i, output.put()) != S_OK) break;
        DXGI_OUTPUT_DESC desc{};
        if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) {
            return true;
        }
    }
    return false;
}

void verify_d3d11_device_matches_d3d12(ID3D11Device* d3d11_device, LUID target_luid) {
    const HRESULT removed = d3d11_device->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        throw_hr("ID3D11Device::GetDeviceRemovedReason", removed, WinCaptureError::Stage::validate);
    }
    com_ptr<IDXGIDevice> dxgi_dev;
    check_hr(d3d11_device->QueryInterface(__uuidof(IDXGIDevice), dxgi_dev.put_void()),
             "ID3D11Device::QueryInterface(IDXGIDevice)", WinCaptureError::Stage::validate);
    com_ptr<IDXGIAdapter> adapter;
    check_hr(dxgi_dev->GetAdapter(adapter.put()), "IDXGIDevice::GetAdapter", WinCaptureError::Stage::validate);
    DXGI_ADAPTER_DESC desc{};
    check_hr(adapter->GetDesc(&desc), "IDXGIAdapter::GetDesc", WinCaptureError::Stage::validate);
    if (!luid_equal(desc.AdapterLuid, target_luid)) {
        throw WinCaptureError(
            std::format("Source ID3D11Texture2D adapter LUID {} does not match D3D12 device LUID {}.",
                        format_luid(desc.AdapterLuid), format_luid(target_luid)),
            WinCaptureError::Stage::validate);
    }
}

void validate_source_texture(ID3D11Texture2D* source, D3D11_TEXTURE2D_DESC& out_desc) {
    if (!source) {
        throw WinCaptureError("Source ID3D11Texture2D is null.", WinCaptureError::Stage::validate);
    }
    source->GetDesc(&out_desc);
    validate_dimensions(out_desc.Width, out_desc.Height);
    if (out_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        throw WinCaptureError(
            std::format("Unsupported ID3D11Texture2D format ({}); only DXGI_FORMAT_B8G8R8A8_UNORM is accepted.",
                        static_cast<unsigned>(out_desc.Format)),
            WinCaptureError::Stage::validate);
    }
    if (out_desc.SampleDesc.Count != 1 || out_desc.MipLevels != 1 || out_desc.ArraySize != 1) {
        throw WinCaptureError(
            "Unsupported ID3D11Texture2D layout (requires single-sample, single-mip, single-slice texture).",
            WinCaptureError::Stage::validate);
    }
    if (out_desc.Usage == D3D11_USAGE_STAGING || out_desc.Usage == D3D11_USAGE_DYNAMIC ||
        out_desc.CPUAccessFlags != 0) {
        throw WinCaptureError(
            "Refusing CPU-mapped or staging ID3D11Texture2D; GPU-resident texture required.",
            WinCaptureError::Stage::validate);
    }
    if ((out_desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) != 0) {
        throw WinCaptureError(
            "Refusing external ID3D11Texture2D with unknown keyed mutex key.",
            WinCaptureError::Stage::validate);
    }
}

struct SharedTextureSlot {
    com_ptr<ID3D12Resource> d3d12_texture;
    com_ptr<ID3D11Texture2D> d3d11_texture;
    std::uint32_t width{};
    std::uint32_t height{};

    [[nodiscard]] bool matches(std::uint32_t w, std::uint32_t h) const noexcept {
        return static_cast<bool>(d3d12_texture) && static_cast<bool>(d3d11_texture) &&
               width == w && height == h;
    }
    void reset() noexcept {
        d3d11_texture = nullptr;
        d3d12_texture = nullptr;
        width = 0;
        height = 0;
    }
};

SharedTextureSlot create_shared_texture_slot(ID3D12Device* d3d12_device,
                                             ID3D11Device* d3d11_device,
                                             std::uint32_t width,
                                             std::uint32_t height) {
    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    heap_props.CreationNodeMask = 1;
    heap_props.VisibleNodeMask = 1;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Alignment = 0;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    // D3D11 opens this shared texture as a renderable BGRA surface.
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    SharedTextureSlot slot{};
    slot.width = width;
    slot.height = height;

    check_hr(d3d12_device->CreateCommittedResource(
                 &heap_props, D3D12_HEAP_FLAG_SHARED, &desc,
                 D3D12_RESOURCE_STATE_COMMON, nullptr,
                 __uuidof(ID3D12Resource), slot.d3d12_texture.put_void()),
             "ID3D12Device::CreateCommittedResource(shared_texture)",
             WinCaptureError::Stage::dx_import);

    UniqueHandle nt_handle;
    check_hr(d3d12_device->CreateSharedHandle(
                 slot.d3d12_texture.get(), nullptr, GENERIC_ALL, nullptr, nt_handle.put()),
             "ID3D12Device::CreateSharedHandle(texture)",
             WinCaptureError::Stage::dx_import);

    com_ptr<ID3D11Device1> d3d11_dev1;
    check_hr(d3d11_device->QueryInterface(__uuidof(ID3D11Device1), d3d11_dev1.put_void()),
             "QueryInterface(ID3D11Device1)",
             WinCaptureError::Stage::dx_import);
    check_hr(d3d11_dev1->OpenSharedResource1(
                 nt_handle.get(), __uuidof(ID3D11Texture2D), slot.d3d11_texture.put_void()),
             "ID3D11Device1::OpenSharedResource1",
             WinCaptureError::Stage::dx_import);

    return slot;
}

struct D3D11SyncResources {
    com_ptr<ID3D11DeviceContext> context;
    com_ptr<ID3D11DeviceContext4> context4;
    com_ptr<ID3D12Fence> d3d12_fence;
    com_ptr<ID3D11Fence> d3d11_fence;
    UniqueHandle fence_event;
    std::uint64_t fence_value{};
    com_ptr<ID3D11Query> query_disjoint;
    com_ptr<ID3D11Query> query_begin;
    com_ptr<ID3D11Query> query_end;

    void init(ID3D12Device* d3d12_device, ID3D11Device* d3d11_device) {
        reset();
        try {
            com_ptr<ID3D11Device5> device5;
            check_hr(d3d11_device->QueryInterface(__uuidof(ID3D11Device5), device5.put_void()),
                     "QueryInterface(ID3D11Device5)", WinCaptureError::Stage::device_setup);
            d3d11_device->GetImmediateContext(context.put());
            if (!context) {
                throw WinCaptureError("ID3D11Device::GetImmediateContext returned null.",
                                      WinCaptureError::Stage::device_setup);
            }
            check_hr(context->QueryInterface(__uuidof(ID3D11DeviceContext4), context4.put_void()),
                     "QueryInterface(ID3D11DeviceContext4)", WinCaptureError::Stage::device_setup);

            check_hr(d3d12_device->CreateFence(0, D3D12_FENCE_FLAG_SHARED,
                                               __uuidof(ID3D12Fence), d3d12_fence.put_void()),
                     "ID3D12Device::CreateFence(shared)", WinCaptureError::Stage::device_setup);
            UniqueHandle fence_handle;
            check_hr(d3d12_device->CreateSharedHandle(d3d12_fence.get(), nullptr, GENERIC_ALL,
                                                      nullptr, fence_handle.put()),
                     "ID3D12Device::CreateSharedHandle(fence)", WinCaptureError::Stage::device_setup);
            check_hr(device5->OpenSharedFence(fence_handle.get(), __uuidof(ID3D11Fence),
                                              d3d11_fence.put_void()),
                     "ID3D11Device5::OpenSharedFence", WinCaptureError::Stage::device_setup);

            fence_event = UniqueHandle(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            if (!fence_event) {
                throw_hr("CreateEventW(d3d11_fence)", HRESULT_FROM_WIN32(GetLastError()),
                         WinCaptureError::Stage::device_setup);
            }
            fence_value = 0;

            D3D11_QUERY_DESC qdesc{};
            qdesc.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
            check_hr(d3d11_device->CreateQuery(&qdesc, query_disjoint.put()),
                     "ID3D11Device::CreateQuery(DISJOINT)", WinCaptureError::Stage::device_setup);
            qdesc.Query = D3D11_QUERY_TIMESTAMP;
            check_hr(d3d11_device->CreateQuery(&qdesc, query_begin.put()),
                     "ID3D11Device::CreateQuery(TIMESTAMP_BEGIN)", WinCaptureError::Stage::device_setup);
            check_hr(d3d11_device->CreateQuery(&qdesc, query_end.put()),
                     "ID3D11Device::CreateQuery(TIMESTAMP_END)", WinCaptureError::Stage::device_setup);
        } catch (...) {
            reset();
            throw;
        }
    }

    void reset() noexcept {
        query_end = nullptr;
        query_begin = nullptr;
        query_disjoint = nullptr;
        fence_event.reset();
        d3d11_fence = nullptr;
        d3d12_fence = nullptr;
        context4 = nullptr;
        context = nullptr;
        fence_value = 0;
    }
};

void d3d_copy_and_prove_complete(D3D11SyncResources& sync,
                                 ID3D11Texture2D* source,
                                 SharedTextureSlot& dst,
                                 WinCaptureTiming& timing) {
    const auto copy_start = Clock::now();
    if (sync.fence_value >= UINT64_MAX - 1) {
        throw WinCaptureError("D3D11 copy fence counter exhausted.", WinCaptureError::Stage::d3d_copy);
    }

    if (!ResetEvent(sync.fence_event.get())) {
        throw_hr("ResetEvent(d3d11_fence)", HRESULT_FROM_WIN32(GetLastError()),
                 WinCaptureError::Stage::d3d_copy);
    }

    sync.context->Begin(sync.query_disjoint.get());
    sync.context->End(sync.query_begin.get());
    sync.context->CopyResource(dst.d3d11_texture.get(), source);
    sync.context->End(sync.query_end.get());
    sync.context->End(sync.query_disjoint.get());

    const std::uint64_t target_value = ++sync.fence_value;
    check_hr(sync.context4->Signal(sync.d3d11_fence.get(), target_value),
             "ID3D11DeviceContext4::Signal", WinCaptureError::Stage::d3d_copy);
    check_hr(sync.d3d11_fence->SetEventOnCompletion(target_value, sync.fence_event.get()),
             "ID3D11Fence::SetEventOnCompletion", WinCaptureError::Stage::d3d_copy);
    sync.context->Flush();

    const auto deadline = Clock::now() + std::chrono::milliseconds(kSyncTimeoutMs);
    for (;;) {
        const std::uint64_t completed = sync.d3d11_fence->GetCompletedValue();
        if (completed == UINT64_MAX) {
            throw_hr("ID3D11Fence::GetCompletedValue(device_removed)",
                     DXGI_ERROR_DEVICE_REMOVED, WinCaptureError::Stage::d3d_copy);
        }
        if (completed >= target_value) {
            break;
        }
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) {
            throw_hr("ID3D11Fence(copy_completion_timeout)",
                     DXGI_ERROR_WAIT_TIMEOUT, WinCaptureError::Stage::d3d_copy);
        }
        const DWORD wait_res = WaitForSingleObject(sync.fence_event.get(), static_cast<DWORD>(remaining));
        if (wait_res == WAIT_FAILED) {
            throw_hr("WaitForSingleObject(d3d11_fence)",
                     HRESULT_FROM_WIN32(GetLastError()), WinCaptureError::Stage::d3d_copy);
        }
    }

    timing.d3d_copy_ms = elapsed_ms(copy_start);
    timing.used_keyed_mutex = false;

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint_data{};
    UINT64 ts_begin = 0;
    UINT64 ts_end = 0;
    const HRESULT r0 = sync.context->GetData(sync.query_disjoint.get(), &disjoint_data,
                                             sizeof(disjoint_data), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    const HRESULT r1 = sync.context->GetData(sync.query_begin.get(), &ts_begin,
                                             sizeof(ts_begin), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    const HRESULT r2 = sync.context->GetData(sync.query_end.get(), &ts_end,
                                             sizeof(ts_end), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    timing.d3d_timestamp_valid =
        (r0 == S_OK && r1 == S_OK && r2 == S_OK &&
         !disjoint_data.Disjoint && disjoint_data.Frequency != 0 && ts_end >= ts_begin);
    if (timing.d3d_timestamp_valid) {
        timing.d3d_gpu_copy_ms =
            1000.0 * static_cast<double>(ts_end - ts_begin) / static_cast<double>(disjoint_data.Frequency);
    }
}

struct DxCopyResources {
    com_ptr<ID3D12CommandAllocator> allocator;
    com_ptr<ID3D12GraphicsCommandList> cmd_list;
    com_ptr<ID3D12Fence> fence;
    UniqueHandle fence_event;
    std::uint64_t fence_value{};

    bool pack_attempted{false};
    com_ptr<ID3D12RootSignature> pack_root_sig;
    com_ptr<ID3D12PipelineState> pack_pso;
    com_ptr<ID3D12DescriptorHeap> srv_heap;

    void init(ID3D12Device* d3d12_device) {
        reset();
        try {
            check_hr(d3d12_device->CreateCommandAllocator(
                         D3D12_COMMAND_LIST_TYPE_DIRECT,
                         __uuidof(ID3D12CommandAllocator), allocator.put_void()),
                     "ID3D12Device::CreateCommandAllocator", WinCaptureError::Stage::dx_import);
            check_hr(d3d12_device->CreateCommandList(
                         0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.get(), nullptr,
                         __uuidof(ID3D12GraphicsCommandList), cmd_list.put_void()),
                     "ID3D12Device::CreateCommandList", WinCaptureError::Stage::dx_import);
            check_hr(cmd_list->Close(), "ID3D12GraphicsCommandList::Close(init)",
                     WinCaptureError::Stage::dx_import);

            check_hr(d3d12_device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                               __uuidof(ID3D12Fence), fence.put_void()),
                     "ID3D12Device::CreateFence(dx_copy)", WinCaptureError::Stage::dx_import);
            fence_event = UniqueHandle(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            if (!fence_event) {
                throw_hr("CreateEventW(d3d12_fence)", HRESULT_FROM_WIN32(GetLastError()),
                         WinCaptureError::Stage::dx_import);
            }
            fence_value = 0;
        } catch (...) {
            reset();
            throw;
        }
    }

    // Lazily compiles the tiny SM 5.0 compute shader using inbox d3dcompiler_47.dll
    // (loaded dynamically so no static d3dcompiler.lib link is required).
    // Returns false only if d3dcompiler_47.dll cannot be loaded; throws on shader
    // compilation or D3D12 pipeline creation errors.
    bool ensure_pack_pipeline(ID3D12Device* d3d12_device) {
        if (pack_pso && pack_root_sig && srv_heap) {
            return true;
        }
        if (pack_attempted) {
            return false;
        }

        // Declare UniqueModule before ID3DBlob com_ptrs so blobs are released
        // before FreeLibrary unloads d3dcompiler_47.dll.
        HMODULE raw_mod = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        UniqueModule compiler_dll(raw_mod);
        if (!compiler_dll) {
            pack_attempted = true;
            return false;
        }

        const auto compile_fn = reinterpret_cast<pD3DCompile>(
            GetProcAddress(compiler_dll.get(), "D3DCompile"));
        if (!compile_fn) {
            pack_attempted = true;
            return false;
        }

        try {
            com_ptr<ID3DBlob> shader_blob;
            com_ptr<ID3DBlob> error_blob;
            const HRESULT compile_hr = compile_fn(
                kPackBgraHlsl, sizeof(kPackBgraHlsl) - 1, "okuread_pack_bgra.hlsl",
                nullptr, nullptr, "main", "cs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                shader_blob.put(), error_blob.put());
            if (FAILED(compile_hr) || !shader_blob) {
                std::string detail;
                if (error_blob && error_blob->GetBufferPointer() && error_blob->GetBufferSize() > 0) {
                    detail.assign(static_cast<const char*>(error_blob->GetBufferPointer()),
                                  error_blob->GetBufferSize());
                }
                throw WinCaptureError(
                    std::format("D3DCompile(pack_bgra) failed (HRESULT=0x{:08X}): {}",
                                static_cast<std::uint32_t>(compile_hr), detail),
                    WinCaptureError::Stage::dx_copy, static_cast<long>(compile_hr));
            }

            D3D12_DESCRIPTOR_RANGE srv_range{};
            srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srv_range.NumDescriptors = 1;
            srv_range.BaseShaderRegister = 0;
            srv_range.RegisterSpace = 0;
            srv_range.OffsetInDescriptorsFromTableStart = 0;

            D3D12_ROOT_PARAMETER params[3]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[0].Constants.ShaderRegister = 0;
            params[0].Constants.RegisterSpace = 0;
            params[0].Constants.Num32BitValues = 2;
            params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable.NumDescriptorRanges = 1;
            params[1].DescriptorTable.pDescriptorRanges = &srv_range;
            params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
            params[2].Descriptor.ShaderRegister = 0;
            params[2].Descriptor.RegisterSpace = 0;
            params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_ROOT_SIGNATURE_DESC rs_desc{};
            rs_desc.NumParameters = 3;
            rs_desc.pParameters = params;
            rs_desc.NumStaticSamplers = 0;
            rs_desc.pStaticSamplers = nullptr;
            rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

            com_ptr<ID3DBlob> serialized_rs;
            com_ptr<ID3DBlob> rs_error;
            check_hr(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                 serialized_rs.put(), rs_error.put()),
                     "D3D12SerializeRootSignature(pack_bgra)", WinCaptureError::Stage::dx_copy);
            check_hr(d3d12_device->CreateRootSignature(
                         0, serialized_rs->GetBufferPointer(), serialized_rs->GetBufferSize(),
                         __uuidof(ID3D12RootSignature), pack_root_sig.put_void()),
                     "ID3D12Device::CreateRootSignature(pack_bgra)", WinCaptureError::Stage::dx_copy);

            D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
            pso_desc.pRootSignature = pack_root_sig.get();
            pso_desc.CS.pShaderBytecode = shader_blob->GetBufferPointer();
            pso_desc.CS.BytecodeLength = shader_blob->GetBufferSize();
            pso_desc.NodeMask = 0;
            pso_desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
            check_hr(d3d12_device->CreateComputePipelineState(
                         &pso_desc, __uuidof(ID3D12PipelineState), pack_pso.put_void()),
                     "ID3D12Device::CreateComputePipelineState(pack_bgra)", WinCaptureError::Stage::dx_copy);

            D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
            heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            heap_desc.NumDescriptors = 1;
            heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            heap_desc.NodeMask = 0;
            check_hr(d3d12_device->CreateDescriptorHeap(
                         &heap_desc, __uuidof(ID3D12DescriptorHeap), srv_heap.put_void()),
                     "ID3D12Device::CreateDescriptorHeap(pack_bgra)", WinCaptureError::Stage::dx_copy);
        } catch (...) {
            srv_heap = nullptr;
            pack_pso = nullptr;
            pack_root_sig = nullptr;
            throw;
        }

        return true;
    }

    void reset() noexcept {
        srv_heap = nullptr;
        pack_pso = nullptr;
        pack_root_sig = nullptr;
        pack_attempted = false;
        fence_event.reset();
        fence = nullptr;
        cmd_list = nullptr;
        allocator = nullptr;
        fence_value = 0;
    }
};

Buffer copy_shared_texture_to_d3d12_buffer(const Context& ctx,
                                           DxCopyResources& dx,
                                           SharedTextureSlot& slot,
                                           ID3D12Fence* d3d11_done_fence,
                                           std::uint64_t d3d11_done_value,
                                           WinCaptureTiming& timing) {
    const auto copy_start = Clock::now();
    const std::uint64_t row_bytes = static_cast<std::uint64_t>(slot.width) * 4ULL;
    const std::uint64_t byte_count = row_bytes * static_cast<std::uint64_t>(slot.height);
    // D3D11 shared texture write and D3D12 copy or shader pack.
    timing.copy_bytes = 2 * byte_count;
    Buffer out_buf = ctx.create_storage_buffer(byte_count, /*host_visible=*/false);
    if (!out_buf.valid() || !out_buf.handle() || static_cast<std::uint64_t>(out_buf.size()) < byte_count) {
        throw WinCaptureError("Context::create_storage_buffer returned an invalid or undersized Buffer.",
                              WinCaptureError::Stage::dx_copy);
    }

    // Held alive across ExecuteCommandLists + fence wait if the unaligned
    // fallback path is ever needed (only when d3dcompiler_47.dll is absent).
    Buffer fallback_padded_buf;

    check_hr(dx.allocator->Reset(), "ID3D12CommandAllocator::Reset", WinCaptureError::Stage::dx_copy);
    check_hr(dx.cmd_list->Reset(dx.allocator.get(), nullptr),
             "ID3D12GraphicsCommandList::Reset", WinCaptureError::Stage::dx_copy);

    bool cmd_open = true;
    struct CmdCloseGuard {
        ID3D12GraphicsCommandList* list{};
        bool* open{};
        ~CmdCloseGuard() {
            if (list && open && *open) {
                (void)list->Close();
                *open = false;
            }
        }
    } cmd_guard{dx.cmd_list.get(), &cmd_open};

    const bool pitch_aligned = (row_bytes % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) == 0ULL;
    if (pitch_aligned) {
        // Fast path: 256-byte row-pitch aligned widths (e.g. 1920, 2560, 3840)
        // copy directly in a single CopyTextureRegion command.
        const D3D12_RESOURCE_BARRIER pre_barriers[2] = {
            make_transition_barrier(slot.d3d12_texture.get(),
                                    D3D12_RESOURCE_STATE_COMMON,
                                    D3D12_RESOURCE_STATE_COPY_SOURCE),
            make_transition_barrier(out_buf.handle(),
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                    D3D12_RESOURCE_STATE_COPY_DEST),
        };
        dx.cmd_list->ResourceBarrier(2, pre_barriers);

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = slot.d3d12_texture.get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src_loc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = out_buf.handle();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint.Offset = 0;
        dst_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        dst_loc.PlacedFootprint.Footprint.Width = slot.width;
        dst_loc.PlacedFootprint.Footprint.Height = slot.height;
        dst_loc.PlacedFootprint.Footprint.Depth = 1;
        dst_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(row_bytes);

        dx.cmd_list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

        const D3D12_RESOURCE_BARRIER post_barriers[2] = {
            make_transition_barrier(slot.d3d12_texture.get(),
                                    D3D12_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12_RESOURCE_STATE_COMMON),
            make_transition_barrier(out_buf.handle(),
                                    D3D12_RESOURCE_STATE_COPY_DEST,
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        dx.cmd_list->ResourceBarrier(2, post_barriers);
    } else if (dx.ensure_pack_pipeline(ctx.device())) {
        // Single compute dispatch directly from shared texture SRV to tightly
        // packed UAV out_buf (no per-row commands, no intermediate buffer).
        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.Texture2D.MostDetailedMip = 0;
        srv_desc.Texture2D.MipLevels = 1;
        srv_desc.Texture2D.PlaneSlice = 0;
        srv_desc.Texture2D.ResourceMinLODClamp = 0.0f;
        ctx.device()->CreateShaderResourceView(slot.d3d12_texture.get(), &srv_desc,
                                               dx.srv_heap->GetCPUDescriptorHandleForHeapStart());

        const D3D12_RESOURCE_BARRIER pre_barrier = make_transition_barrier(
            slot.d3d12_texture.get(),
            D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        dx.cmd_list->ResourceBarrier(1, &pre_barrier);

        ID3D12DescriptorHeap* heaps[1] = {dx.srv_heap.get()};
        dx.cmd_list->SetDescriptorHeaps(1, heaps);
        dx.cmd_list->SetComputeRootSignature(dx.pack_root_sig.get());
        dx.cmd_list->SetPipelineState(dx.pack_pso.get());
        const std::uint32_t dims[2] = {slot.width, slot.height};
        dx.cmd_list->SetComputeRoot32BitConstants(0, 2, dims, 0);
        dx.cmd_list->SetComputeRootDescriptorTable(1, dx.srv_heap->GetGPUDescriptorHandleForHeapStart());
        dx.cmd_list->SetComputeRootUnorderedAccessView(2, out_buf.handle()->GetGPUVirtualAddress());
        dx.cmd_list->Dispatch((slot.width + 15u) / 16u, (slot.height + 15u) / 16u, 1u);

        const D3D12_RESOURCE_BARRIER post_barriers[2] = {
            make_transition_barrier(slot.d3d12_texture.get(),
                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                    D3D12_RESOURCE_STATE_COMMON),
            make_uav_barrier(out_buf.handle()),
        };
        dx.cmd_list->ResourceBarrier(2, post_barriers);
    } else {
        // Fallback when d3dcompiler_47.dll is unavailable: copy into a 256B-aligned
        // intermediate GPU buffer, then compact rows into out_buf on the GPU.
        const std::uint64_t align = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
        const std::uint64_t aligned_pitch = (row_bytes + align - 1ULL) & ~(align - 1ULL);
        const std::uint64_t padded_bytes =
            aligned_pitch * static_cast<std::uint64_t>(slot.height - 1u) + row_bytes;
        timing.copy_bytes += byte_count; // Extra copy from padded rows to packed output.
        fallback_padded_buf = ctx.create_storage_buffer(padded_bytes, /*host_visible=*/false);
        if (!fallback_padded_buf.valid() || !fallback_padded_buf.handle() ||
            static_cast<std::uint64_t>(fallback_padded_buf.size()) < padded_bytes) {
            throw WinCaptureError("Failed to allocate intermediate aligned GPU copy buffer.",
                                  WinCaptureError::Stage::dx_copy);
        }

        const D3D12_RESOURCE_BARRIER pre_barriers[3] = {
            make_transition_barrier(slot.d3d12_texture.get(),
                                    D3D12_RESOURCE_STATE_COMMON,
                                    D3D12_RESOURCE_STATE_COPY_SOURCE),
            make_transition_barrier(fallback_padded_buf.handle(),
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                    D3D12_RESOURCE_STATE_COPY_DEST),
            make_transition_barrier(out_buf.handle(),
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                    D3D12_RESOURCE_STATE_COPY_DEST),
        };
        dx.cmd_list->ResourceBarrier(3, pre_barriers);

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = slot.d3d12_texture.get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src_loc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = fallback_padded_buf.handle();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint.Offset = 0;
        dst_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        dst_loc.PlacedFootprint.Footprint.Width = slot.width;
        dst_loc.PlacedFootprint.Footprint.Height = slot.height;
        dst_loc.PlacedFootprint.Footprint.Depth = 1;
        dst_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(aligned_pitch);
        dx.cmd_list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

        const D3D12_RESOURCE_BARRIER mid_barrier = make_transition_barrier(
            fallback_padded_buf.handle(),
            D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
        dx.cmd_list->ResourceBarrier(1, &mid_barrier);

        for (std::uint32_t y = 0; y < slot.height; ++y) {
            dx.cmd_list->CopyBufferRegion(
                out_buf.handle(), static_cast<std::uint64_t>(y) * row_bytes,
                fallback_padded_buf.handle(), static_cast<std::uint64_t>(y) * aligned_pitch,
                row_bytes);
        }

        const D3D12_RESOURCE_BARRIER post_barriers[3] = {
            make_transition_barrier(slot.d3d12_texture.get(),
                                    D3D12_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12_RESOURCE_STATE_COMMON),
            make_transition_barrier(fallback_padded_buf.handle(),
                                    D3D12_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            make_transition_barrier(out_buf.handle(),
                                    D3D12_RESOURCE_STATE_COPY_DEST,
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        dx.cmd_list->ResourceBarrier(3, post_barriers);
    }

    check_hr(dx.cmd_list->Close(), "ID3D12GraphicsCommandList::Close", WinCaptureError::Stage::dx_copy);
    cmd_open = false;

    if (d3d11_done_fence && d3d11_done_value > 0) {
        check_hr(ctx.queue()->Wait(d3d11_done_fence, d3d11_done_value),
                 "ID3D12CommandQueue::Wait(shared_d3d11_fence)", WinCaptureError::Stage::dx_copy);
    }

    ID3D12CommandList* lists[1] = {dx.cmd_list.get()};
    ctx.queue()->ExecuteCommandLists(1, lists);

    auto drain_queue_safely = [&]() noexcept {
        try {
            ctx.wait_idle();
        } catch (...) {
        }
    };

    if (dx.fence_value >= UINT64_MAX - 1) {
        drain_queue_safely();
        throw WinCaptureError("D3D12 copy fence counter exhausted.", WinCaptureError::Stage::dx_copy);
    }
    if (!ResetEvent(dx.fence_event.get())) {
        const DWORD err = GetLastError();
        drain_queue_safely();
        throw_hr("ResetEvent(d3d12_fence)", HRESULT_FROM_WIN32(err), WinCaptureError::Stage::dx_copy);
    }

    const std::uint64_t target_value = ++dx.fence_value;
    const HRESULT sig_hr = ctx.queue()->Signal(dx.fence.get(), target_value);
    if (FAILED(sig_hr)) {
        drain_queue_safely();
        throw_hr("ID3D12CommandQueue::Signal", sig_hr, WinCaptureError::Stage::dx_copy);
    }
    const HRESULT evt_hr = dx.fence->SetEventOnCompletion(target_value, dx.fence_event.get());
    if (FAILED(evt_hr)) {
        drain_queue_safely();
        throw_hr("ID3D12Fence::SetEventOnCompletion", evt_hr, WinCaptureError::Stage::dx_copy);
    }

    const auto deadline = Clock::now() + std::chrono::milliseconds(kSyncTimeoutMs);
    for (;;) {
        const std::uint64_t completed = dx.fence->GetCompletedValue();
        if (completed == UINT64_MAX) {
            drain_queue_safely();
            throw_hr("ID3D12Fence::GetCompletedValue(device_removed)",
                     DXGI_ERROR_DEVICE_REMOVED, WinCaptureError::Stage::dx_copy);
        }
        if (completed >= target_value) {
            break;
        }
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) {
            // Ensure the GPU is no longer referencing any temporary resources
            // before stack RAII destroys them (Windows TDR bounds real hangs).
            drain_queue_safely();
            throw_hr("ID3D12Fence(dx_copy_timeout)",
                     DXGI_ERROR_WAIT_TIMEOUT, WinCaptureError::Stage::dx_copy);
        }
        const DWORD wait_res = WaitForSingleObject(dx.fence_event.get(), static_cast<DWORD>(remaining));
        if (wait_res == WAIT_FAILED) {
            const DWORD err = GetLastError();
            drain_queue_safely();
            throw_hr("WaitForSingleObject(d3d12_fence)",
                     HRESULT_FROM_WIN32(err), WinCaptureError::Stage::dx_copy);
        }
    }

    timing.dx_copy_ms = elapsed_ms(copy_start);
    return out_buf;
}

} // namespace

struct WinCapturer::Impl {
    const Context* ctx{};
    LUID adapter_luid{};
    com_ptr<IDXGIFactory1> factory;
    com_ptr<IDXGIAdapter1> adapter;
    com_ptr<ID3D11Device> d3d_device;
    wgd11::IDirect3DDevice capture_device{nullptr};
    D3D11SyncResources sync;
    SharedTextureSlot cached_shared;
    DxCopyResources dx;
    bool wgc_supported{false};

    explicit Impl(const Context& context) : ctx(&context) {
        adapter_luid = validate_context_for_win_capture(context);
        dx.init(context.device());
    }

    ~Impl() {
        release_cached_storage();
        drop_d3d_device();
        dx.reset();
    }

    void release_cached_storage() noexcept {
        cached_shared.reset();
    }

    void drop_d3d_device() noexcept {
        cached_shared.reset();
        sync.reset();
        capture_device = nullptr;
        d3d_device = nullptr;
        adapter = nullptr;
        factory = nullptr;
    }

    void ensure_d3d_device() try {
        if (d3d_device) {
            if (factory && factory->IsCurrent() && SUCCEEDED(d3d_device->GetDeviceRemovedReason())) {
                return;
            }
            drop_d3d_device();
        }
        check_hr(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void()),
                 "CreateDXGIFactory1", WinCaptureError::Stage::device_setup);
        adapter = find_matching_dxgi_adapter(factory.get(), adapter_luid);

        const HRESULT hr = D3D11CreateDevice(
            adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, d3d_device.put(), nullptr, nullptr);
        check_hr(hr, "D3D11CreateDevice", WinCaptureError::Stage::device_setup);

        com_ptr<ID3D11DeviceContext> immediate;
        d3d_device->GetImmediateContext(immediate.put());
        com_ptr<ID3D11Multithread> multithread;
        check_hr(immediate->QueryInterface(__uuidof(ID3D11Multithread), multithread.put_void()),
                 "QueryInterface(ID3D11Multithread)", WinCaptureError::Stage::device_setup);
        (void)multithread->SetMultithreadProtected(TRUE);
        if (!multithread->GetMultithreadProtected()) {
            throw WinCaptureError("Failed to enable D3D11 multithread protection.",
                                  WinCaptureError::Stage::device_setup);
        }

        sync.init(ctx->device(), d3d_device.get());
    } catch (...) {
        // Do not reuse a device with partially initialized fences or queries.
        drop_d3d_device();
        throw;
    }

    const wgd11::IDirect3DDevice& ensure_capture_device() {
        if (!wgc_supported) {
            wgc_supported = wgc::GraphicsCaptureSession::IsSupported();
            if (!wgc_supported) {
                throw WinCaptureError("Windows.Graphics.Capture is unavailable on this system.",
                                      WinCaptureError::Stage::capture_setup);
            }
        }
        if (!capture_device) {
            com_ptr<IDXGIDevice> dxgi_dev;
            check_hr(d3d_device->QueryInterface(__uuidof(IDXGIDevice), dxgi_dev.put_void()),
                     "QueryInterface(IDXGIDevice)", WinCaptureError::Stage::capture_setup);
            com_ptr<IInspectable> inspectable;
            check_hr(CreateDirect3D11DeviceFromDXGIDevice(dxgi_dev.get(), inspectable.put()),
                     "CreateDirect3D11DeviceFromDXGIDevice", WinCaptureError::Stage::capture_setup);
            capture_device = inspectable.as<wgd11::IDirect3DDevice>();
        }
        return capture_device;
    }

    SharedTextureSlot& acquire_shared_slot(std::uint32_t width, std::uint32_t height,
                                           SharedTextureSlot& temporary,
                                           WinCaptureTiming& timing) {
        const auto import_start = Clock::now();
        const std::uint64_t bytes =
            static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4ULL;
        if (bytes <= kCachedSharedTextureLimitBytes) {
            if (!cached_shared.matches(width, height)) {
                cached_shared.reset();
                cached_shared = create_shared_texture_slot(ctx->device(), d3d_device.get(), width, height);
            }
            timing.dx_import_ms = elapsed_ms(import_start);
            return cached_shared;
        }
        cached_shared.reset();
        temporary = create_shared_texture_slot(ctx->device(), d3d_device.get(), width, height);
        timing.dx_import_ms = elapsed_ms(import_start);
        return temporary;
    }

    Buffer import_on_device(ID3D11Texture2D* source, WinCaptureTiming* out_timing) {
        const auto total_start = Clock::now();
        adapter_luid = validate_context_for_win_capture(*ctx);

        D3D11_TEXTURE2D_DESC desc{};
        validate_source_texture(source, desc);

        com_ptr<ID3D11Device> src_device;
        source->GetDevice(src_device.put());
        if (!src_device) {
            throw WinCaptureError("ID3D11Texture2D::GetDevice returned null.",
                                  WinCaptureError::Stage::validate);
        }
        verify_d3d11_device_matches_d3d12(src_device.get(), adapter_luid);

        WinCaptureTiming t{};
        t.width = desc.Width;
        t.height = desc.Height;
        t.bytes = static_cast<std::uint64_t>(desc.Width) * static_cast<std::uint64_t>(desc.Height) * 4ULL;
        t.wgc_used = false;
        t.setup_ms = elapsed_ms(total_start);

        if (d3d_device && src_device.get() == d3d_device.get()) {
            SharedTextureSlot temporary;
            try {
                SharedTextureSlot& shared_slot = acquire_shared_slot(desc.Width, desc.Height, temporary, t);
                d3d_copy_and_prove_complete(sync, source, shared_slot, t);
                Buffer buf = copy_shared_texture_to_d3d12_buffer(
                    *ctx, dx, shared_slot, sync.d3d12_fence.get(), sync.fence_value, t);
                t.total_ms = elapsed_ms(total_start);
                g_last_timing = t;
                if (out_timing) *out_timing = t;
                return buf;
            } catch (...) {
                cached_shared.reset();
                throw;
            }
        }

        // Caller supplied a texture on its own ID3D11Device (same LUID).
        D3D11SyncResources local_sync;
        local_sync.init(ctx->device(), src_device.get());
        t.setup_ms = elapsed_ms(total_start);

        const auto import_start = Clock::now();
        SharedTextureSlot local_slot =
            create_shared_texture_slot(ctx->device(), src_device.get(), desc.Width, desc.Height);
        t.dx_import_ms = elapsed_ms(import_start);

        d3d_copy_and_prove_complete(local_sync, source, local_slot, t);
        Buffer buf = copy_shared_texture_to_d3d12_buffer(
            *ctx, dx, local_slot, local_sync.d3d12_fence.get(), local_sync.fence_value, t);
        t.total_ms = elapsed_ms(total_start);
        g_last_timing = t;
        if (out_timing) *out_timing = t;
        return buf;
    }

    Buffer capture_monitor_once(HMONITOR monitor, int width, int height, WinCaptureTiming* out_timing,
                                const std::function<bool()>& cancelled) {
        const auto total_start = Clock::now();
        adapter_luid = validate_context_for_win_capture(*ctx);
        if (!monitor) {
            throw WinCaptureError("Target HMONITOR is null.", WinCaptureError::Stage::validate);
        }
        if (width <= 0 || height <= 0) {
            throw WinCaptureError(
                std::format("Invalid requested monitor dimensions {}x{}.", width, height),
                WinCaptureError::Stage::validate);
        }
        validate_dimensions(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));

        MONITORINFOEXW mon_info{};
        mon_info.cbSize = sizeof(mon_info);
        if (!GetMonitorInfoW(monitor, &mon_info)) {
            throw_hr("GetMonitorInfoW", HRESULT_FROM_WIN32(GetLastError()), WinCaptureError::Stage::topology);
        }
        const int mon_w = mon_info.rcMonitor.right - mon_info.rcMonitor.left;
        const int mon_h = mon_info.rcMonitor.bottom - mon_info.rcMonitor.top;
        if (mon_w != width || mon_h != height) {
            throw WinCaptureError(
                std::format("Monitor dimensions ({}x{}) do not match requested {}x{}.",
                            mon_w, mon_h, width, height),
                WinCaptureError::Stage::topology);
        }

        WinCaptureTiming t{};
        t.width = static_cast<std::uint32_t>(width);
        t.height = static_cast<std::uint32_t>(height);
        t.bytes = static_cast<std::uint64_t>(t.width) * static_cast<std::uint64_t>(t.height) * 4ULL;
        t.wgc_used = true;

        ScopedRoInit ro_init;

        try {
            ensure_d3d_device();
            t.cross_adapter = !adapter_owns_monitor(adapter.get(), monitor);
            const auto& direct3d = ensure_capture_device();
            t.setup_ms = elapsed_ms(total_start);

            const auto capture_start = Clock::now();
            const auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            wgc::GraphicsCaptureItem item{nullptr};
            check_hr(interop->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)),
                     "IGraphicsCaptureItemInterop::CreateForMonitor", WinCaptureError::Stage::capture_setup);
            const auto item_size = item.Size();
            if (item_size.Width != width || item_size.Height != height) {
                throw WinCaptureError(
                    std::format("WGC item size ({}x{}) does not match requested {}x{}.",
                                item_size.Width, item_size.Height, width, height),
                    WinCaptureError::Stage::topology);
            }

            const auto wake = std::make_shared<WakeEvent>();
            ScopedWgcClose held;
            held.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                direct3d, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, item_size);
            auto arrived_revoker = held.pool.FrameArrived(
                winrt::auto_revoke, [wake](auto&&, auto&&) { SetEvent(wake->event.get()); });
            auto closed_revoker = item.Closed(
                winrt::auto_revoke, [wake](auto&&, auto&&) {
                    wake->closed.store(true, std::memory_order_release);
                    SetEvent(wake->event.get());
                });

            held.session = held.pool.CreateCaptureSession(item);
            if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
                held.session.IsCursorCaptureEnabled(false);
            }
            // Leave Windows default border/consent policy in effect.
            const auto check_cancel = [&] {
                if (cancelled && cancelled()) {
                    throw WinCaptureError("Capture cancelled.", WinCaptureError::Stage::wait_frame, E_ABORT);
                }
            };
            check_cancel();
            held.session.StartCapture();

            const auto wait_start = Clock::now();
            while (!(held.frame = held.pool.TryGetNextFrame())) {
                check_cancel();
                if (wake->closed.load(std::memory_order_acquire)) {
                    throw WinCaptureError("Monitor capture item closed before delivering a frame.",
                                          WinCaptureError::Stage::wait_frame, RO_E_CLOSED);
                }
                const double waited_ms = elapsed_ms(wait_start);
                if (waited_ms >= static_cast<double>(kFrameWaitTimeoutMs)) {
                    throw_hr("WGC(first_frame_timeout)", HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                             WinCaptureError::Stage::wait_frame);
                }
                const DWORD chunk_ms = static_cast<DWORD>(
                    std::min<double>(50.0, static_cast<double>(kFrameWaitTimeoutMs) - waited_ms));
                if (WaitForSingleObject(wake->event.get(), std::max<DWORD>(1u, chunk_ms)) == WAIT_FAILED) {
                    throw_hr("WaitForSingleObject(wgc_frame)",
                             HRESULT_FROM_WIN32(GetLastError()), WinCaptureError::Stage::wait_frame);
                }
            }
            check_cancel();
            t.capture_ms = elapsed_ms(capture_start);

            const auto content_size = held.frame.ContentSize();
            if (content_size.Width != width || content_size.Height != height) {
                throw WinCaptureError(
                    std::format("WGC frame ContentSize ({}x{}) does not match requested {}x{}.",
                                content_size.Width, content_size.Height, width, height),
                    WinCaptureError::Stage::topology);
            }

            const auto access =
                held.frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            com_ptr<ID3D11Texture2D> os_tex;
            check_hr(access->GetInterface(__uuidof(ID3D11Texture2D), os_tex.put_void()),
                     "IDirect3DDxgiInterfaceAccess::GetInterface", WinCaptureError::Stage::wait_frame);

            D3D11_TEXTURE2D_DESC os_desc{};
            validate_source_texture(os_tex.get(), os_desc);
            if (os_desc.Width != t.width || os_desc.Height != t.height) {
                throw WinCaptureError(
                    std::format("WGC surface texture size ({}x{}) does not match requested {}x{}.",
                                os_desc.Width, os_desc.Height, t.width, t.height),
                    WinCaptureError::Stage::topology);
            }
            com_ptr<ID3D11Device> owner_dev;
            os_tex->GetDevice(owner_dev.put());
            if (owner_dev.get() != d3d_device.get()) {
                throw WinCaptureError("WGC delivered a surface owned by an unexpected D3D11 device.",
                                      WinCaptureError::Stage::wait_frame, DXGI_ERROR_UNSUPPORTED);
            }

            // Copy OS frame on GPU and prove completion via shared ID3D11Fence
            // while still holding os_tex and held.frame.
            SharedTextureSlot temporary;
            SharedTextureSlot& shared_slot = acquire_shared_slot(t.width, t.height, temporary, t);
            d3d_copy_and_prove_complete(sync, os_tex.get(), shared_slot, t);

            // Release the OS texture and close the capture session/pool immediately
            // after copy completion, before copying/packing on D3D12.
            const auto close_start = Clock::now();
            os_tex = nullptr;
            arrived_revoker.revoke();
            closed_revoker.revoke();
            held.close();
            t.close_ms = elapsed_ms(close_start);

            check_cancel();

            Buffer buf = copy_shared_texture_to_d3d12_buffer(
                *ctx, dx, shared_slot, sync.d3d12_fence.get(), sync.fence_value, t);
            t.total_ms = elapsed_ms(total_start);
            g_last_timing = t;
            if (out_timing) *out_timing = t;
            return buf;
        } catch (const WinCaptureError&) {
            cached_shared.reset();
            if (d3d_device && FAILED(d3d_device->GetDeviceRemovedReason())) {
                drop_d3d_device();
            }
            throw;
        } catch (const std::bad_alloc&) {
            cached_shared.reset();
            throw WinCaptureError("Out of memory during Windows monitor capture.",
                                  WinCaptureError::Stage::capture_setup, E_OUTOFMEMORY);
        } catch (const winrt::hresult_error& ex) {
            cached_shared.reset();
            const HRESULT hr = static_cast<HRESULT>(ex.code());
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
                hr == DXGI_ERROR_DEVICE_HUNG ||
                (d3d_device && FAILED(d3d_device->GetDeviceRemovedReason()))) {
                drop_d3d_device();
            }
            throw WinCaptureError(
                std::format("WinRT capture error (HRESULT=0x{:08X}): {}",
                            static_cast<std::uint32_t>(hr), winrt::to_string(ex.message())),
                WinCaptureError::Stage::capture_setup, static_cast<long>(hr));
        } catch (...) {
            drop_d3d_device();
            throw;
        }
    }
};

WinCaptureTiming last_win_capture_timing() noexcept {
    return g_last_timing;
}

WinCapturer::WinCapturer(const Context& ctx) : impl_(std::make_unique<Impl>(ctx)) {}
WinCapturer::~WinCapturer() = default;

Buffer WinCapturer::capture_monitor(HMONITOR monitor, int width, int height, WinCaptureTiming* timing,
                                    const std::function<bool()>& cancelled) {
    return impl_->capture_monitor_once(monitor, width, height, timing, cancelled);
}

Buffer WinCapturer::import_texture(ID3D11Texture2D* texture, WinCaptureTiming* timing) {
    return impl_->import_on_device(texture, timing);
}

void WinCapturer::release_cached_storage() noexcept {
    if (impl_) impl_->release_cached_storage();
}

Buffer capture_monitor(const Context& ctx, HMONITOR monitor, int width, int height, WinCaptureTiming* timing) {
    WinCapturer capturer(ctx);
    return capturer.capture_monitor(monitor, width, height, timing);
}

Buffer import_texture(const Context& ctx, ID3D11Texture2D* texture, WinCaptureTiming* timing) {
    WinCapturer capturer(ctx);
    return capturer.import_texture(texture, timing);
}

} // namespace okuread::directml

#endif // _WIN32
