#include "capture.hpp"
#include "gpu_copy.hpp"
#include "isolated_desktop.hpp"
#include "read_failure.hpp"
#include <okuread/prototype/packaged_gpu.hpp>
#include <cuda_d3d11_interop.h>
#include <dxgi1_6.h>
#include <d3d11_4.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <algorithm>
#include <atomic>
#include <map>

namespace okuread::prototype {
namespace {
using winrt::com_ptr;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
std::uint64_t key(LUID id) { return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(id.HighPart))<<32)|id.LowPart; }
BOOL CALLBACK collect(HMONITOR monitor,HDC,LPRECT,LPARAM argument) {
    reinterpret_cast<std::vector<HMONITOR>*>(argument)->push_back(monitor);return TRUE;
}
// Take one snapshot for the whole inventory, even with several outputs.
std::vector<DISPLAYCONFIG_PATH_INFO> active_paths() {
    UINT32 np{},nm{};
    if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&np,&nm)!=ERROR_SUCCESS || np>256 || nm>1024)
        throw std::runtime_error("Current display color metadata is unavailable.");
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&np,paths.data(),&nm,modes.data(),nullptr)!=ERROR_SUCCESS)
        throw std::runtime_error(worker_message::display_configuration_changed);
    paths.resize(np);
    return paths;
}
void display_metadata(Monitor& monitor,std::span<const DISPLAYCONFIG_PATH_INFO> paths) {
    for(const auto& path:paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),path.sourceInfo.adapterId,path.sourceInfo.id};
        if(DisplayConfigGetDeviceInfo(&source.header)!=ERROR_SUCCESS || monitor.name!=source.viewGdiDeviceName)continue;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
        color.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,sizeof(color),path.targetInfo.adapterId,path.targetInfo.id};
        if(DisplayConfigGetDeviceInfo(&color.header)!=ERROR_SUCCESS)throw std::runtime_error("Display color state is unavailable.");
        const bool hdr=color.advancedColorEnabled!=0;
        float white=80;
        if(hdr) {
            DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
            level.header={DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,sizeof(level),path.targetInfo.adapterId,path.targetInfo.id};
            if(DisplayConfigGetDeviceInfo(&level.header)!=ERROR_SUCCESS || !level.SDRWhiteLevel || level.SDRWhiteLevel>125000)
                throw std::runtime_error("The HDR desktop white level is unavailable.");
            white=static_cast<float>(level.SDRWhiteLevel)*.08F;
        }
        if(!monitor.paths.empty() && (monitor.hdr!=hdr || monitor.white_nits!=white || monitor.rotation!=static_cast<unsigned>(path.targetInfo.rotation)))throw std::runtime_error("Cloned displays have incompatible color or rotation settings.");
        monitor.hdr=hdr;monitor.white_nits=white;monitor.rotation=static_cast<unsigned>(path.targetInfo.rotation);
        monitor.paths.push_back({key(path.sourceInfo.adapterId),key(path.targetInfo.adapterId),path.sourceInfo.id,path.targetInfo.id});
    }
    if(monitor.paths.empty())throw std::runtime_error(worker_message::adapter_disappeared);
    std::sort(monitor.paths.begin(),monitor.paths.end());
}
struct Wake {
    winrt::handle event{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    std::atomic<bool> closed{};
    Wake() { winrt::check_bool(static_cast<bool>(event)); }
};
struct CaptureClose {
    GraphicsCaptureSession session{nullptr};Direct3D11CaptureFramePool pool{nullptr};Direct3D11CaptureFrame frame{nullptr};
    void close() noexcept { try { if(frame){frame.Close();frame=nullptr;}if(session){session.Close();session=nullptr;}if(pool){pool.Close();pool=nullptr;} } catch(...) { ExitProcess(3); } }
    ~CaptureClose() { close(); }
};
}
struct Capture::Impl {
    static constexpr std::uint64_t retained_image_limit=128ULL*1024*1024;
    struct Device {
        com_ptr<ID3D11Device> d3d;int cuda{-1};
        IDirect3DDevice capture_device{nullptr};
        struct Slot {
            UINT width{},height{};
            DXGI_FORMAT format{};
            std::unique_ptr<OwnedCopySlot> image;
            bool matches(const D3D11_TEXTURE2D_DESC& desc) const noexcept {
                return image && width==desc.Width && height==desc.Height && format==desc.Format;
            }
            std::uint64_t bytes() const noexcept {return image?image->observed_resident_bytes():0;}
        };
        // One adapter often serves a laptop panel and a different external
        // screen. Keep the two most recent formats under one shared budget.
        Slot recent,other;
        std::uint64_t retained() const noexcept {return recent.bytes()+other.bytes();}
        void require_idle() const {
            if((recent.image && !recent.image->available()) || (other.image && !other.image->available()))
                throw std::logic_error("An owned buffer still has an unread copy or active reader.");
        }
        void clear_slots() {require_idle();recent={};other={};}
        OwnedCopySlot* copy(ID3D11Texture2D* source,const D3D11_TEXTURE2D_DESC& desc,
                            std::unique_ptr<OwnedCopySlot>& temporary,CaptureTiming* timing) {
            require_idle();
            const auto bytes=std::uint64_t(desc.Width)*desc.Height*(desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:8U);
            if(other.matches(desc))std::swap(recent,other);
            if(recent.matches(desc)) {
                recent.image->copy(source);
                if(timing)timing->storage_reused=true;
                return recent.image.get();
            }
            // Free space before allocation. Charge any extra observed cost
            // of registration before retaining the new slot across reads.
            other={};
            if(bytes>retained_image_limit || recent.bytes()>retained_image_limit-bytes)recent={};
            temporary=std::make_unique<OwnedCopySlot>(d3d.get(),cuda,bytes);
            temporary->copy(source);
            const auto observed=temporary->observed_resident_bytes();
            if(observed>retained_image_limit)return temporary.get();
            if(recent.bytes()<=retained_image_limit-observed)other=std::move(recent);
            recent={desc.Width,desc.Height,desc.Format,std::move(temporary)};
            return recent.image.get();
        }
    };
    // A capture target describes one monitor for the current overlay session.
    // It owns no frame pool, session or frame; see Capture::prepare_targets.
    struct Target {
        Monitor monitor;
        GraphicsCaptureItem item{nullptr};
        std::shared_ptr<std::atomic<bool>> closed=std::make_shared<std::atomic<bool>>(false);
        GraphicsCaptureItem::Closed_revoker revoke;
    };
    com_ptr<IDXGIFactory1> factory;std::map<std::uint64_t,Device> devices;std::map<HMONITOR,Target> targets;
    bool capture_supported{};

    const IDirect3DDevice& capture_device(Device& device) {
        // Remember a successful probe while this capture backend is healthy.
        // An unavailable result can be retried, and Windows still enforces
        // capture access when creating and starting each session.
        if(!capture_supported) {
            capture_supported=GraphicsCaptureSession::IsSupported();
            if(!capture_supported)throw std::runtime_error("Windows Graphics Capture is unavailable.");
        }
        if(!device.capture_device) {
            const auto dxgi=device.d3d.as<IDXGIDevice>();
            com_ptr<IInspectable> inspectable;
            winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),inspectable.put()));
            device.capture_device=inspectable.as<IDirect3DDevice>();
        }
        return device.capture_device;
    }

    static bool matches(const Target& target,const Monitor& monitor){
        return target.monitor==monitor && !*target.closed;
    }
    Target& target(const Monitor& monitor,Device& device){
        if(auto it=targets.find(monitor.handle);it!=targets.end()){if(matches(it->second,monitor))return it->second;targets.erase(it);}
        (void)capture_device(device);
        Target result;result.monitor=monitor;
        const auto interop=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForMonitor(monitor.handle,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(result.item)));
        result.revoke=result.item.Closed(winrt::auto_revoke,[flag=result.closed](auto&&,auto&&){*flag=true;});
        return targets.insert_or_assign(monitor.handle,std::move(result)).first->second;
    }
    Impl() {
        winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1),factory.put_void()));
        // Establish blocking waits before any CUDA/D3D interop call can create
        // a primary context. This process owns all of these contexts.
        // No device, or a driver older than this worker, is named to the person
        // (Opus, UI round 5). Nothing is allocated yet, so it unwinds safely.
        const auto init=cuInit(0);
        if(init==CUDA_ERROR_NO_DEVICE || init==CUDA_ERROR_SYSTEM_DRIVER_MISMATCH)
            throw std::runtime_error(worker_message::no_nvidia_gpu);
        if(init!=CUDA_SUCCESS)gpu_fault(static_cast<int>(init),"capture_driver_init");
        int count{};if(cuDeviceGetCount(&count)!=CUDA_SUCCESS || count<1)throw std::runtime_error(worker_message::no_nvidia_gpu);
        for(int i=0;i<count;++i) {
            unsigned flags{};int active{};
            if(cuDevicePrimaryCtxGetState(i,&flags,&active)!=CUDA_SUCCESS)throw std::runtime_error("Cannot establish the GPU wait policy.");
            if(!active && cuDevicePrimaryCtxSetFlags(i,CU_CTX_SCHED_BLOCKING_SYNC)!=CUDA_SUCCESS)throw std::runtime_error("Cannot configure blocking GPU waits.");
        }
    }
    struct Adapter { std::uint64_t id;com_ptr<IDXGIAdapter1> dxgi;std::optional<int> probed; };
    std::vector<Adapter> graphics_adapters() {
        if(!factory->IsCurrent()) {
            com_ptr<IDXGIFactory1> current;
            winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1),current.put_void()));
            for(const auto& [id,d]:devices){(void)id;d.require_idle();}
            targets.clear();devices.clear();factory=std::move(current);
        }
        std::vector<Adapter> result;
        for(UINT i=0;;++i) {
            com_ptr<IDXGIAdapter1> adapter;
            const auto hr=factory->EnumAdapters1(i,adapter.put());
            if(hr==DXGI_ERROR_NOT_FOUND)break;
            winrt::check_hresult(hr);
            DXGI_ADAPTER_DESC1 desc{};winrt::check_hresult(adapter->GetDesc1(&desc));
            // A usable NVIDIA device can expose zero DXGI outputs on a laptop.
            if(desc.VendorId==0x10de && !(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE))
                result.push_back({key(desc.AdapterLuid),std::move(adapter),{}});
        }
        return result;
    }
    int try_device(const Adapter& adapter) {
        if(auto it=devices.find(adapter.id);it!=devices.end()) {
            if(SUCCEEDED(it->second.d3d->GetDeviceRemovedReason()))return it->second.cuda;
            it->second.require_idle();
            std::erase_if(targets,[&](const auto& entry){return entry.second.monitor.route.frame_adapter==adapter.id;});
            devices.erase(it);
        }
        Device result;
        const auto hr=D3D11CreateDevice(adapter.dxgi.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,result.d3d.put(),nullptr,nullptr);
        if(hr==E_OUTOFMEMORY)throw std::runtime_error(worker_message::gpu_memory_low);
        if(FAILED(hr))return -1;
        // The free-threaded pool and the reader may touch the same
        // immediate context. The fence copy also needs Device5 / Context4.
        com_ptr<ID3D11DeviceContext> context;
        result.d3d->GetImmediateContext(context.put());
        const auto multithread=context.try_as<ID3D11Multithread>();
        if(!multithread || !result.d3d.try_as<ID3D11Device5>() || !context.try_as<ID3D11DeviceContext4>())return -1;
        (void)multithread->SetMultithreadProtected(TRUE);
        if(!multithread->GetMultithreadProtected())return -1;
        unsigned count{};int cuda[16]{};
        const auto status=cudaD3D11GetDevices(&count,cuda,16,result.d3d.get(),cudaD3D11DeviceListAll);
        if(status!=cudaSuccess) {
            (void)cudaGetLastError();
            if(status==cudaErrorInsufficientDriver)throw std::runtime_error(worker_message::no_nvidia_gpu);
            if(status==cudaErrorMemoryAllocation)throw std::runtime_error(worker_message::gpu_memory_low);
            return -1;
        }
        if(count!=1 || cuda[0]<0)return -1;
#ifdef OKUREAD_INSTALLED_LAYOUT
        // Apply the same architecture check as setup before committing the
        // route. An unsupported adapter must not hide a usable second GPU.
        cudaDeviceProp properties{};
        if(cudaGetDeviceProperties(&properties,cuda[0])!=cudaSuccess){(void)cudaGetLastError();return -1;}
        if(!packaged_gpu(properties.major*10+properties.minor))return -1;
#endif
        result.cuda=cuda[0];
        return devices.emplace(adapter.id,std::move(result)).first->second.cuda;
    }
    Device& device(const Monitor& monitor) {
        const auto it=devices.find(monitor.route.frame_adapter);
        if(it==devices.end() || it->second.cuda!=monitor.route.cuda_device)
            throw std::runtime_error(worker_message::adapter_disappeared);
        return it->second;
    }
};
Capture::Capture():impl_(std::make_unique<Impl>()) { }
Capture::~Capture()=default;
std::vector<Monitor> Capture::inventory() {
    std::vector<HMONITOR> handles;winrt::check_bool(EnumDisplayMonitors(nullptr,nullptr,collect,reinterpret_cast<LPARAM>(&handles)));
    if(handles.empty() || handles.size()>32)throw std::runtime_error("The enabled monitor inventory is unavailable or exceeds this prototype's bound.");
    auto adapters=impl_->graphics_adapters();
    const auto paths=active_paths();
    std::vector<Monitor> monitors;
    for(const auto handle:handles) {
        MONITORINFOEXW info{};info.cbSize=sizeof(info);winrt::check_bool(GetMonitorInfoW(handle,&info));
        Monitor monitor;monitor.handle=handle;monitor.desktop={info.rcMonitor.left,info.rcMonitor.top,info.rcMonitor.right-info.rcMonitor.left,info.rcMonitor.bottom-info.rcMonitor.top};
        monitor.name=info.szDevice;
        if(!monitor.desktop.valid() || monitor.desktop.width>30720 || monitor.desktop.height>30720)throw std::runtime_error("An enabled display exceeds the qualified coordinate bounds.");
        // QueryDisplayConfig identifies the active source independently of the
        // GPU that can own capture textures. Never substitute a different panel.
        display_metadata(monitor,paths);
        const auto route=choose_capture_route(monitor.paths,adapters,[&](auto& adapter){
            // Remember failed probes only until the next inventory.
            if(!adapter.probed)adapter.probed=impl_->try_device(adapter);
            return *adapter.probed;
        });
        if(!route)throw std::runtime_error(worker_message::monitor_interop);
        monitor.route=*route;monitors.push_back(std::move(monitor));
    }
    std::sort(monitors.begin(),monitors.end(),[](const Monitor& a,const Monitor& b) { return a.desktop.y!=b.desktop.y?a.desktop.y<b.desktop.y:a.desktop.x<b.desktop.x; });
    // Any topology, size, name or adapter difference drops that target.
    for(auto it=impl_->targets.begin();it!=impl_->targets.end();)
        it=std::any_of(monitors.begin(),monitors.end(),[&](const Monitor& m){return m.handle==it->first && Impl::matches(it->second,m);})?std::next(it):impl_->targets.erase(it);
    return monitors;
}
std::unique_ptr<OwnedFrame> Capture::once(const Monitor& monitor,cudaStream_t stream,const Cancel& cancel,const Progress& progress,CaptureTiming* timing) try {
    if(timing)*timing={};auto phase=std::chrono::steady_clock::now();
    const auto mark=[&](CaptureTiming::Stage stage){
        if(timing) {
            timing->milliseconds[stage]+=elapsed_ms(phase);
            if(stage<CaptureTiming::close)timing->stage=static_cast<CaptureTiming::Stage>(stage+1);
        }
        phase=std::chrono::steady_clock::now();
    };
    const auto note=[&](const char* message) { if(progress)progress(message); };
    note("Starting Windows monitor capture");
    const auto device_began=std::chrono::steady_clock::now();
    auto& device=impl_->device(monitor);select_device(device.cuda);
    if(timing)timing->device_ms=elapsed_ms(device_began);
    const auto target_began=std::chrono::steady_clock::now();if(timing)timing->target_reused=impl_->targets.contains(monitor.handle);
    // A failed or abandoned capture never leaves its target for a later read.
    struct DropTarget { Impl& impl;HMONITOR handle;bool keep{};~DropTarget(){if(!keep)impl.targets.erase(handle);} } drop{*impl_,monitor.handle};
    auto& target=impl_->target(monitor,device);const auto item=target.item;const auto& direct3d=device.capture_device;
    if(timing){timing->target_ms=elapsed_ms(target_began);timing->target_reused=timing->target_reused && impl_->targets.contains(monitor.handle);}
    const auto size=item.Size();if(size.Width!=monitor.desktop.width || size.Height!=monitor.desktop.height)throw std::runtime_error(worker_message::display_configuration_changed);
    mark(CaptureTiming::item);
    const auto wake=std::make_shared<Wake>();CaptureClose held;
    held.pool=Direct3D11CaptureFramePool::CreateFreeThreaded(direct3d,monitor.hdr?DirectXPixelFormat::R16G16B16A16Float:DirectXPixelFormat::B8G8R8A8UIntNormalized,2,size);
    const auto arrived=held.pool.FrameArrived(winrt::auto_revoke,[wake](auto&&,auto&&) { SetEvent(wake->event.get()); });
    const auto closed=item.Closed(winrt::auto_revoke,[wake](auto&&,auto&&) { wake->closed=true;SetEvent(wake->event.get()); });
    mark(CaptureTiming::pool);
    held.session=held.pool.CreateCaptureSession(item);
    if(winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession",L"IsCursorCaptureEnabled"))held.session.IsCursorCaptureEnabled(false);
    // Default Windows border/consent policy stays in effect.
    mark(CaptureTiming::session);
    held.session.StartCapture();const auto began=std::chrono::steady_clock::now();note("Waiting for the Windows monitor frame");
    while(!(held.frame=held.pool.TryGetNextFrame())) {
        if(cancel())return {};
        if(wake->closed || *target.closed)throw std::runtime_error(worker_message::display_configuration_changed);
        if(elapsed_ms(began)>5000)winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        if(WaitForSingleObject(wake->event.get(),50)==WAIT_FAILED)winrt::throw_last_error();
    }
    if(cancel())return {};
    mark(CaptureTiming::first_frame);
    const auto access=held.frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    com_ptr<ID3D11Texture2D> source;winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),source.put_void()));
    D3D11_TEXTURE2D_DESC desc{};source->GetDesc(&desc);const auto content=held.frame.ContentSize();
    if(content.Width!=size.Width || content.Height!=size.Height || desc.Width!=static_cast<UINT>(size.Width) || desc.Height!=static_cast<UINT>(size.Height))
        throw std::runtime_error(worker_message::display_configuration_changed);
    // Never guess at a mutex key, convert the format here or transfer an
    // OS texture owned by another D3D device to CUDA.
    com_ptr<ID3D11Device> owner;source->GetDevice(owner.put());
    if(owner.get()!=device.d3d.get() || (desc.MiscFlags&D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) ||
       desc.Format!=(monitor.hdr?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_B8G8R8A8_UNORM) ||
       desc.SampleDesc.Count!=1 || desc.MipLevels!=1 || desc.ArraySize!=1)
        winrt::throw_hresult(DXGI_ERROR_UNSUPPORTED);
    note("Copying the captured image on the GPU");
    std::unique_ptr<OwnedCopySlot> temporary;
    auto* slot=device.copy(source.get(),desc,temporary,timing);
    mark(CaptureTiming::copy);
    struct UnreadCopy {
        OwnedCopySlot* slot;
        ~UnreadCopy(){if(slot)slot->discard();}
    } unread{slot};
    // Return the OS allocation only after its copy fence. No CUDA reader has
    // started. Close the capture source before mapping the owned allocation.
    note("Stopping monitor capture");source=nullptr;held.close();mark(CaptureTiming::close);if(cancel())return {};
    note("Opening the owned GPU image for OCR");
    auto result=slot->open(stream,monitor.hdr,monitor.white_nits);unread.slot=nullptr;drop.keep=!*target.closed;return result;
} catch(const std::bad_alloc&) {
    // C++/WinRT converts a failed frame allocation (E_OUTOFMEMORY)
    // into bad_alloc before the HRESULT handler can see it.
    throw std::runtime_error(worker_message::monitor_memory);
} catch(const winrt::hresult_error& failure) {
    // The session, callbacks, pending copy and target are gone before a
    // recoverable failure reaches the worker. Faulted devices are retired.
    const auto hr=static_cast<HRESULT>(failure.code());
    if(hr==E_OUTOFMEMORY)throw std::runtime_error(worker_message::gpu_memory_low);
    if(hr==DXGI_ERROR_ACCESS_LOST || hr==RO_E_CLOSED)
        throw std::runtime_error(worker_message::display_configuration_changed);
    if(hr==DXGI_ERROR_DEVICE_REMOVED || hr==DXGI_ERROR_DEVICE_RESET || hr==DXGI_ERROR_DEVICE_HUNG ||
       FAILED(impl_->device(monitor).d3d->GetDeviceRemovedReason()))throw;
    const auto message=monitor.route.hybrid() && hr!=E_ACCESSDENIED?
        worker_message::hybrid_capture:worker_message::capture_unavailable;
    throw CaptureFailure(message,timing?timing->stage:CaptureTiming::item,hr);
}
std::unique_ptr<OwnedFrame> Capture::generated_test(const Monitor& monitor,cudaStream_t stream,bool fp16,CaptureTiming* timing,bool readable) {
    if(readable && (!on_isolated_test_desktop() || fp16))throw std::logic_error("Readable generated capture requires a private BGRA fixture.");
    if(timing)*timing={};
    auto& device=impl_->device(monitor);select_device(device.cuda);
    D3D11_TEXTURE2D_DESC desc{};desc.Width=37;desc.Height=23;desc.MipLevels=1;desc.ArraySize=1;desc.Format=fp16?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    std::vector<std::uint32_t> pixels(37*23,0xff123456);std::vector<std::uint64_t> linear(37*23,0x3c00340038003c00ULL);
    if(readable){
        desc.Width=640;desc.Height=160;pixels.assign(640*160,0xffffffffU);
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=640;info.bmiHeader.biHeight=-160;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        void* bits{};const auto dc=CreateCompatibleDC(nullptr);const auto bitmap=dc?CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0):nullptr;
        const auto font=CreateFontW(-48,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Arial");
        if(!dc || !bitmap || !font){if(font)DeleteObject(font);if(bitmap)DeleteObject(bitmap);if(dc)DeleteDC(dc);throw std::runtime_error("Generated reading fixture allocation failed.");}
        const auto old_bitmap=SelectObject(dc,bitmap),old_font=SelectObject(dc,font);
        std::fill_n(static_cast<std::uint32_t*>(bits),640*160,0xffffffffU);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(0,0,0));
        const bool drawn=TextOutW(dc,24,40,L"OkuRead generated reading",25)!=FALSE;GdiFlush();
        std::copy_n(static_cast<const std::uint32_t*>(bits),pixels.size(),pixels.data());for(auto& value:pixels)value|=0xff000000U;
        SelectObject(dc,old_font);SelectObject(dc,old_bitmap);DeleteObject(font);DeleteObject(bitmap);DeleteDC(dc);
        if(!drawn)throw std::runtime_error("Generated reading fixture drawing failed.");
    }
    D3D11_SUBRESOURCE_DATA data{fp16?static_cast<void*>(linear.data()):static_cast<void*>(pixels.data()),desc.Width*(fp16?8U:4U),0};com_ptr<ID3D11Texture2D> source;
    winrt::check_hresult(device.d3d->CreateTexture2D(&desc,&data,source.put()));
    std::unique_ptr<OwnedCopySlot> temporary;
    const auto copied=std::chrono::steady_clock::now();auto* slot=device.copy(source.get(),desc,temporary,timing);
    if(timing)timing->milliseconds[CaptureTiming::copy]=elapsed_ms(copied);
    const auto closing=std::chrono::steady_clock::now();source=nullptr;
    if(timing)timing->milliseconds[CaptureTiming::close]=elapsed_ms(closing);
    return slot->open(stream,fp16,80.0F);
}
void Capture::prepare_targets(const std::vector<Monitor>& monitors) {
    for(const auto& monitor:monitors)(void)impl_->target(monitor,impl_->device(monitor));
}
void Capture::release_targets() noexcept { impl_->targets.clear(); }
void Capture::release_owned_buffers() {
    for(const auto& [id,device]:impl_->devices){(void)id;device.require_idle();}
    for(auto& [id,device]:impl_->devices){(void)id;device.clear_slots();}
}
std::uint64_t Capture::retained_image_bytes(int cuda_device) const noexcept {
    std::uint64_t bytes{};for(const auto& [id,device]:impl_->devices){(void)id;if(device.cuda==cuda_device)bytes+=device.retained();}return bytes;
}
}
