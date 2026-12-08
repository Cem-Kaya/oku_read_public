#include "capture.hpp"
#include "gpu_copy.hpp"
#include "isolated_desktop.hpp"
#include "read_failure.hpp"
#include <cuda_d3d11_interop.h>
#include <dxgi1_6.h>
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
void color_metadata(Monitor& monitor) {
    UINT32 np{},nm{};
    if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&np,&nm)!=ERROR_SUCCESS || np>256 || nm>1024)
        throw std::runtime_error("Current display color metadata is unavailable.");
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&np,paths.data(),&nm,modes.data(),nullptr)!=ERROR_SUCCESS)
        throw std::runtime_error("The display configuration changed. Refresh again.");
    bool found=false;
    for(UINT32 i=0;i<np;++i) {
        const auto& path=paths[i];DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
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
        if(found && (monitor.hdr!=hdr || monitor.white_nits!=white || monitor.rotation!=static_cast<unsigned>(path.targetInfo.rotation)))throw std::runtime_error("Cloned displays have incompatible color or rotation settings.");
        monitor.hdr=hdr;monitor.white_nits=white;monitor.rotation=static_cast<unsigned>(path.targetInfo.rotation);found=true;
    }
    if(!found)throw std::runtime_error("An enabled monitor has no active display path.");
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
        com_ptr<IDXGIAdapter1> adapter;com_ptr<ID3D11Device> d3d;int cuda{-1};
        IDirect3DDevice capture_device{nullptr};
        std::unique_ptr<OwnedCopySlot> owned;
    };
    // A capture target describes one monitor for the current overlay session.
    // It owns no frame pool, session or frame; see Capture::prepare_targets.
    struct Target {
        Rect desktop;std::uint64_t adapter{};std::wstring name;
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
        return target.desktop==monitor.desktop && target.adapter==key(monitor.adapter) && target.name==monitor.name && !*target.closed;
    }
    Target& target(const Monitor& monitor,Device& device){
        if(auto it=targets.find(monitor.handle);it!=targets.end()){if(matches(it->second,monitor))return it->second;targets.erase(it);}
        (void)capture_device(device);
        Target result;result.desktop=monitor.desktop;result.adapter=key(monitor.adapter);result.name=monitor.name;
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
    Device& device(const Monitor& monitor) {
        const auto id=key(monitor.adapter);if(auto it=devices.find(id);it!=devices.end())return it->second;
        Device result;
        for(UINT i=0;;++i) {
            com_ptr<IDXGIAdapter1> adapter;if(factory->EnumAdapters1(i,adapter.put())==DXGI_ERROR_NOT_FOUND)break;
            DXGI_ADAPTER_DESC1 desc{};winrt::check_hresult(adapter->GetDesc1(&desc));
            if(key(desc.AdapterLuid)!=id)continue;result.adapter=adapter;
            winrt::check_hresult(D3D11CreateDevice(adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                nullptr,0,D3D11_SDK_VERSION,result.d3d.put(),nullptr,nullptr));
            unsigned count{};int cuda[16]{};const auto status=cudaD3D11GetDevices(&count,cuda,16,result.d3d.get(),cudaD3D11DeviceListAll);
            // The runtime's first call is where a driver older than it shows; no device
            // here means this monitor's adapter is not an NVIDIA GPU.
            if(status==cudaErrorInsufficientDriver){(void)cudaGetLastError();throw std::runtime_error(worker_message::no_nvidia_gpu);}
            if(status!=cudaSuccess || count!=1) {
                (void)cudaGetLastError();throw std::runtime_error(worker_message::monitor_not_nvidia);
            }
            result.cuda=cuda[0];break;
        }
        if(!result.d3d)throw std::runtime_error(worker_message::adapter_disappeared);
        return devices.emplace(id,std::move(result)).first->second;
    }
};
Capture::Capture():impl_(std::make_unique<Impl>()) { }
Capture::~Capture()=default;
std::vector<Monitor> Capture::inventory() {
    std::vector<HMONITOR> handles;winrt::check_bool(EnumDisplayMonitors(nullptr,nullptr,collect,reinterpret_cast<LPARAM>(&handles)));
    if(handles.empty() || handles.size()>32)throw std::runtime_error("The enabled monitor inventory is unavailable or exceeds this prototype's bound.");
    std::vector<Monitor> monitors;
    for(const auto handle:handles) {
        MONITORINFOEXW info{};info.cbSize=sizeof(info);winrt::check_bool(GetMonitorInfoW(handle,&info));
        Monitor monitor;monitor.handle=handle;monitor.desktop={info.rcMonitor.left,info.rcMonitor.top,info.rcMonitor.right-info.rcMonitor.left,info.rcMonitor.bottom-info.rcMonitor.top};
        monitor.name=info.szDevice;
        if(!monitor.desktop.valid() || monitor.desktop.width>30720 || monitor.desktop.height>30720)throw std::runtime_error("An enabled display exceeds the qualified coordinate bounds.");
        bool found=false;
        for(UINT a=0;!found;++a) {
            com_ptr<IDXGIAdapter1> adapter;if(impl_->factory->EnumAdapters1(a,adapter.put())==DXGI_ERROR_NOT_FOUND)break;
            for(UINT o=0;;++o) {
                com_ptr<IDXGIOutput> output;if(adapter->EnumOutputs(o,output.put())==DXGI_ERROR_NOT_FOUND)break;
                DXGI_OUTPUT_DESC desc{};winrt::check_hresult(output->GetDesc(&desc));if(desc.Monitor!=handle)continue;
                DXGI_ADAPTER_DESC1 ad{};winrt::check_hresult(adapter->GetDesc1(&ad));monitor.adapter=ad.AdapterLuid;found=true;break;
            }
        }
        if(!found)throw std::runtime_error("An enabled monitor cannot be matched to a graphics adapter.");
        color_metadata(monitor);monitor.cuda_device=impl_->device(monitor).cuda;monitors.push_back(std::move(monitor));
    }
    std::sort(monitors.begin(),monitors.end(),[](const Monitor& a,const Monitor& b) { return a.desktop.y!=b.desktop.y?a.desktop.y<b.desktop.y:a.desktop.x<b.desktop.x; });
    // Any topology, size, name or adapter difference drops that target.
    for(auto it=impl_->targets.begin();it!=impl_->targets.end();)
        it=std::any_of(monitors.begin(),monitors.end(),[&](const Monitor& m){return m.handle==it->first && Impl::matches(it->second,m);})?std::next(it):impl_->targets.erase(it);
    return monitors;
}
std::unique_ptr<OwnedFrame> Capture::once(const Monitor& monitor,cudaStream_t stream,const Cancel& cancel,const Progress& progress,CaptureTiming* timing) {
    if(timing)*timing={};auto phase=std::chrono::steady_clock::now();
    const auto mark=[&](CaptureTiming::Stage stage){if(timing)timing->milliseconds[stage]+=elapsed_ms(phase);phase=std::chrono::steady_clock::now();};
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
    const auto size=item.Size();if(size.Width!=monitor.desktop.width || size.Height!=monitor.desktop.height)throw std::runtime_error("The monitor size changed. Refresh again.");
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
        if(wake->closed || *target.closed || elapsed_ms(began)>5000)throw std::runtime_error("No monitor frame arrived. Check Windows capture permission and Refresh.");
        if(WaitForSingleObject(wake->event.get(),50)==WAIT_FAILED)throw std::runtime_error("Capture notification failed.");
    }
    if(cancel())return {};
    mark(CaptureTiming::first_frame);
    const auto access=held.frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    com_ptr<ID3D11Texture2D> source;winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),source.put_void()));
    D3D11_TEXTURE2D_DESC desc{};source->GetDesc(&desc);const auto content=held.frame.ContentSize();
    if(content.Width!=size.Width || content.Height!=size.Height || desc.Width!=static_cast<UINT>(size.Width) || desc.Height!=static_cast<UINT>(size.Height))
        throw std::runtime_error("The display changed during capture. No partial snapshot was published.");
    note("Copying the captured image on the GPU");
    const auto bytes=std::uint64_t(desc.Width)*desc.Height*(monitor.hdr?8U:4U);
    // Keep one bounded owned slot per adapter, not a monitor-sized allocation
    // for every display. Oversize displays still work through an ephemeral
    // slot under the existing per-request VRAM admission check.
    std::unique_ptr<OwnedCopySlot> temporary;
    OwnedCopySlot* slot{};
    if(bytes<=Impl::retained_image_limit) {
        if(!device.owned)device.owned=std::make_unique<OwnedCopySlot>(device.d3d.get(),device.cuda,Impl::retained_image_limit);
        slot=device.owned.get();
    } else {
        if(device.owned && !device.owned->available())throw std::logic_error("An earlier owned image is still in use.");
        device.owned.reset();temporary=std::make_unique<OwnedCopySlot>(device.d3d.get(),device.cuda,bytes);slot=temporary.get();
    }
    slot->copy(source.get());mark(CaptureTiming::copy);
    struct UnreadCopy {
        OwnedCopySlot* slot;
        ~UnreadCopy(){if(slot)slot->discard();}
    } unread{slot};
    // Return the OS allocation only after its copy fence. No CUDA reader has
    // started. Close the capture source before mapping the owned allocation.
    note("Stopping monitor capture");source=nullptr;held.close();mark(CaptureTiming::close);if(cancel())return {};
    note("Opening the owned GPU image for OCR");
    auto result=slot->open(stream,monitor.hdr,monitor.white_nits);unread.slot=nullptr;drop.keep=!*target.closed;return result;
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
    if(!device.owned)device.owned=std::make_unique<OwnedCopySlot>(device.d3d.get(),device.cuda,Impl::retained_image_limit);
    const auto copied=std::chrono::steady_clock::now();device.owned->copy(source.get());
    if(timing)timing->milliseconds[CaptureTiming::copy]=elapsed_ms(copied);
    const auto closing=std::chrono::steady_clock::now();source=nullptr;
    if(timing)timing->milliseconds[CaptureTiming::close]=elapsed_ms(closing);
    return device.owned->open(stream,fp16,80.0F);
}
void Capture::prepare_targets(const std::vector<Monitor>& monitors) {
    for(const auto& monitor:monitors)(void)impl_->target(monitor,impl_->device(monitor));
}
void Capture::release_targets() noexcept { impl_->targets.clear(); }
std::size_t Capture::target_count() const noexcept { return impl_->targets.size(); }
void Capture::release_owned_buffers() {
    for(const auto& [id,device]:impl_->devices) {
        (void)id;if(device.owned && !device.owned->available())throw std::logic_error("Cannot release an owned buffer with an unread copy or active reader.");
    }
    for(auto& [id,device]:impl_->devices){(void)id;device.owned.reset();}
}
std::uint64_t Capture::retained_image_bytes(int cuda_device) const noexcept {
    std::uint64_t bytes{};for(const auto& [id,device]:impl_->devices){(void)id;if(device.cuda==cuda_device && device.owned)bytes+=device.owned->observed_resident_bytes();}return bytes;
}
}
