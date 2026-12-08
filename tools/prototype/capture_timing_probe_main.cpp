// Owner-visible Windows.Graphics.Capture timing and ordering probe (desktop
// reservation required; council round 2 track B).
//
// Splits the product's per-read capture cost (support check, D3D wrapper,
// activation factory, CreateForMonitor, pool, session, first frame) and tests
// which parts may be created before the capture barrier. Ordering cases show
// one small solid-colour marker window (no text), hide it, flush composition
// (the barrier) and count exact marker pixels in the frame each variant would
// accept. Only counts and timings are printed; no image, pixel or text is
// written anywhere. Never reads Magnifier state; never sends input.
//
// Usage: oku_read_capture_timing_probe <trials> <gap-ms>
#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using Clock=std::chrono::steady_clock;
constexpr std::uint8_t marker_r=0x12,marker_g=0xF0,marker_b=0x9A;
constexpr int side=256;
double ms(Clock::time_point since){return std::chrono::duration<double,std::milli>(Clock::now()-since).count();}
// SystemRelativeTime is QPC-based in 100 ns units.
std::int64_t qpc_100ns(){LARGE_INTEGER c{},f{};QueryPerformanceCounter(&c);QueryPerformanceFrequency(&f);return static_cast<std::int64_t>(static_cast<long double>(c.QuadPart)*1e7L/f.QuadPart);}
LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM w,LPARAM l){
    if(message==WM_ERASEBKGND){RECT r{};GetClientRect(window,&r);const auto brush=CreateSolidBrush(RGB(marker_r,marker_g,marker_b));FillRect(reinterpret_cast<HDC>(w),&r,brush);DeleteObject(brush);return 1;}
    return DefWindowProcW(window,message,w,l);
}
void pump(){MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}}
struct Live {
    Direct3D11CaptureFramePool pool{nullptr};GraphicsCaptureSession session{nullptr};HANDLE event{CreateEventW(nullptr,FALSE,FALSE,nullptr)};winrt::event_token token{};
    ~Live(){try{if(session)session.Close();if(pool){pool.FrameArrived(token);pool.Close();}}catch(...){}CloseHandle(event);}
};
struct Probe {
    winrt::com_ptr<ID3D11Device> device;winrt::com_ptr<ID3D11DeviceContext> context;HMONITOR monitor{};RECT bounds{};POINT origin{};
    Probe(){
        winrt::check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,context.put()));
        monitor=MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY);MONITORINFO info{sizeof(info)};GetMonitorInfoW(monitor,&info);bounds=info.rcMonitor;
        origin={bounds.left+(bounds.right-bounds.left-side)/2,bounds.top+(bounds.bottom-bounds.top-side)/2};
    }
    IDirect3DDevice wrap(){winrt::com_ptr<IInspectable> i;winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(),i.put()));return i.as<IDirect3DDevice>();}
    GraphicsCaptureItem item(){
        const auto interop=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem result{nullptr};winrt::check_hresult(interop->CreateForMonitor(monitor,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(result)));return result;
    }
    void arm(Live& live,const IDirect3DDevice& rt,const GraphicsCaptureItem& target){
        live.pool=Direct3D11CaptureFramePool::CreateFreeThreaded(rt,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,target.Size());
        live.token=live.pool.FrameArrived([e=live.event](auto&&,auto&&){SetEvent(e);});
        live.session=live.pool.CreateCaptureSession(target);live.session.IsCursorCaptureEnabled(false);
    }
    Direct3D11CaptureFrame next(Live& live,double timeout_ms){
        const auto began=Clock::now();Direct3D11CaptureFrame frame{nullptr};
        while(!(frame=live.pool.TryGetNextFrame())){const auto left=timeout_ms-ms(began);if(left<=0)return nullptr;WaitForSingleObject(live.event,static_cast<DWORD>(left<50?left+1:50));}
        return frame;
    }
    long long marker_pixels(const Direct3D11CaptureFrame& frame){
        winrt::com_ptr<ID3D11Texture2D> source;
        winrt::check_hresult(frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>()->GetInterface(__uuidof(ID3D11Texture2D),source.put_void()));
        D3D11_TEXTURE2D_DESC desc{};desc.Width=side;desc.Height=side;desc.MipLevels=1;desc.ArraySize=1;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;
        desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;winrt::com_ptr<ID3D11Texture2D> staging;winrt::check_hresult(device->CreateTexture2D(&desc,nullptr,staging.put()));
        const D3D11_BOX box{static_cast<UINT>(origin.x-bounds.left),static_cast<UINT>(origin.y-bounds.top),0,static_cast<UINT>(origin.x-bounds.left+side),static_cast<UINT>(origin.y-bounds.top+side),1};
        context->CopySubresourceRegion(staging.get(),0,0,0,0,source.get(),0,&box);
        D3D11_MAPPED_SUBRESOURCE mapped{};winrt::check_hresult(context->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));long long count{};
        for(int y=0;y<side;++y){const auto* row=static_cast<const std::uint8_t*>(mapped.pData)+static_cast<size_t>(y)*mapped.RowPitch;
            for(int x=0;x<side;++x){const auto* p=row+x*4;count+=p[0]==marker_b && p[1]==marker_g && p[2]==marker_r;}}
        context->Unmap(staging.get(),0);return count;
    }
    HWND marker(){
        const auto w=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"OkuReadCaptureTimingMarker",L"",WS_POPUP,origin.x,origin.y,side,side,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!w)throw std::runtime_error("marker window");ShowWindow(w,SW_SHOWNOACTIVATE);UpdateWindow(w);pump();DwmFlush();DwmFlush();pump();return w;
    }
};
void row(const char* name,int trial,const char* fields){std::printf("{\"event\":\"capture_timing_probe\",\"case\":\"%s\",\"trial\":%d,%s}\n",name,trial,fields);std::fflush(stdout);}
}
int wmain(int argc,wchar_t** argv){
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const int trials=argc>1?_wtoi(argv[1]):10;const DWORD gap=argc>2?static_cast<DWORD>(_wtoi(argv[2])):1000;
    HDESK input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);wchar_t name[128]{};DWORD needed{};
    if(!input || !GetUserObjectInformationW(input,UOI_NAME,name,sizeof(name),&needed) || std::wstring(name)!=L"Default"){std::printf("{\"event\":\"capture_timing_probe\",\"passed\":false,\"reason\":\"input desktop unavailable\"}\n");return 3;}
    CloseDesktop(input);
    WNDCLASSW c{};c.lpfnWndProc=procedure;c.hInstance=GetModuleHandleW(nullptr);c.lpszClassName=L"OkuReadCaptureTimingMarker";RegisterClassW(&c);
    char f[1024];
    try{
        Probe probe;const auto cached_rt=probe.wrap();const auto cached_item=probe.item();
        for(int t=0;t<trials;++t){
            {   // Product sequence, every stage split.
                auto at=Clock::now();const bool supported=GraphicsCaptureSession::IsSupported();const double s_supported=ms(at);
                at=Clock::now();const auto rt=probe.wrap();const double s_wrap=ms(at);
                at=Clock::now();const auto interop=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();const double s_factory=ms(at);
                at=Clock::now();GraphicsCaptureItem item{nullptr};winrt::check_hresult(interop->CreateForMonitor(probe.monitor,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(item)));const double s_item=ms(at);
                at=Clock::now();(void)item.Size();const double s_size=ms(at);
                Live live;at=Clock::now();probe.arm(live,rt,item);const double s_arm=ms(at);
                const auto start_qpc=qpc_100ns();at=Clock::now();live.session.StartCapture();const double s_start=ms(at);
                const auto frame=probe.next(live,5000);const double s_first=ms(at);
                const double frame_minus_start=frame?(frame.SystemRelativeTime().count()-start_qpc)/1e4:0;
                at=Clock::now();if(frame)frame.Close();live.session.Close();live.session=nullptr;const double s_close=ms(at);
                std::snprintf(f,sizeof f,"\"supported\":%d,\"supported_ms\":%.3f,\"wrap_ms\":%.3f,\"factory_ms\":%.3f,\"create_item_ms\":%.3f,\"size_ms\":%.3f,\"pool_session_ms\":%.3f,\"start_call_ms\":%.3f,\"first_frame_ms\":%.3f,\"frame_minus_start_ms\":%.3f,\"close_ms\":%.3f,\"frame\":%d",
                    supported,s_supported,s_wrap,s_factory,s_item,s_size,s_arm,s_start,s_first,frame_minus_start,s_close,frame?1:0);row("fresh",t,f);
            }
            Sleep(gap);
            {   // Item and D3D wrapper kept from earlier; pool and session fresh.
                Live live;auto at=Clock::now();probe.arm(live,cached_rt,cached_item);const double s_arm=ms(at);
                const auto start_qpc=qpc_100ns();at=Clock::now();live.session.StartCapture();const auto frame=probe.next(live,5000);const double s_first=ms(at);
                std::snprintf(f,sizeof f,"\"pool_session_ms\":%.3f,\"first_frame_ms\":%.3f,\"frame_minus_start_ms\":%.3f,\"frame\":%d",s_arm,s_first,frame?(frame.SystemRelativeTime().count()-start_qpc)/1e4:0,frame?1:0);row("cached_item",t,f);
                if(frame)frame.Close();
            }
            Sleep(gap);
            {   // Ordering: item created while the marker is composed; after the
                // marker hides and the barrier flushes, a fresh pool/session starts.
                const auto w=probe.marker();const auto item=probe.item();ShowWindow(w,SW_HIDE);DwmFlush();const auto barrier=qpc_100ns();
                Live live;probe.arm(live,cached_rt,item);const auto at=Clock::now();live.session.StartCapture();const auto frame=probe.next(live,5000);const double s_first=ms(at);
                const auto pixels=frame?probe.marker_pixels(frame):-1;const double rel=frame?(frame.SystemRelativeTime().count()-barrier)/1e4:0;if(frame)frame.Close();
                DestroyWindow(w);pump();
                std::snprintf(f,sizeof f,"\"marker_pixels\":%lld,\"first_frame_ms\":%.3f,\"frame_minus_barrier_ms\":%.3f",pixels,s_first,rel);row("item_before_barrier",t,f);
            }
            Sleep(gap);
            {   // Ordering: pool and session created (not started) while the
                // marker is composed; started after hide and barrier.
                const auto w=probe.marker();Live live;probe.arm(live,cached_rt,cached_item);ShowWindow(w,SW_HIDE);DwmFlush();const auto barrier=qpc_100ns();
                const auto at=Clock::now();live.session.StartCapture();const auto frame=probe.next(live,5000);const double s_first=ms(at);
                const auto pixels=frame?probe.marker_pixels(frame):-1;const double rel=frame?(frame.SystemRelativeTime().count()-barrier)/1e4:0;if(frame)frame.Close();
                DestroyWindow(w);pump();
                std::snprintf(f,sizeof f,"\"marker_pixels\":%lld,\"first_frame_ms\":%.3f,\"frame_minus_barrier_ms\":%.3f",pixels,s_first,rel);row("session_before_barrier",t,f);
            }
            Sleep(gap);
            {   // Evidence only (not a product mechanism): a session started while
                // the marker is composed keeps running; after hide and barrier,
                // accept the first frame stamped after the barrier.
                const auto w=probe.marker();Live live;probe.arm(live,cached_rt,cached_item);live.session.StartCapture();
                auto early=probe.next(live,1000);const auto early_pixels=early?probe.marker_pixels(early):-1;if(early)early.Close();
                ShowWindow(w,SW_HIDE);DwmFlush();const auto barrier=qpc_100ns();const auto at=Clock::now();
                int stale{};long long stale_marker{};Direct3D11CaptureFrame accepted{nullptr};
                while(ms(at)<1000){
                    auto frame=probe.next(live,1000-ms(at));if(!frame)break;
                    if(frame.SystemRelativeTime().count()>barrier){accepted=frame;break;}
                    ++stale;stale_marker+=probe.marker_pixels(frame)>0;frame.Close();
                }
                const double s_wait=ms(at);const auto pixels=accepted?probe.marker_pixels(accepted):-1;if(accepted)accepted.Close();
                DestroyWindow(w);pump();
                std::snprintf(f,sizeof f,"\"early_marker_pixels\":%lld,\"stale_frames\":%d,\"stale_with_marker\":%lld,\"accepted\":%d,\"marker_pixels\":%lld,\"wait_ms\":%.3f",early_pixels,stale,stale_marker,accepted?1:0,pixels,s_wait);row("warm_session",t,f);
            }
            Sleep(gap);
        }
    }catch(const std::exception& e){std::printf("{\"event\":\"capture_timing_probe\",\"passed\":false,\"reason\":\"%s\"}\n",e.what());return 1;}
    catch(const winrt::hresult_error& e){std::printf("{\"event\":\"capture_timing_probe\",\"passed\":false,\"hresult\":%d}\n",static_cast<int>(e.code()));return 1;}
    std::printf("{\"event\":\"capture_timing_probe\",\"completed\":true,\"images_saved\":false}\n");return 0;
}
