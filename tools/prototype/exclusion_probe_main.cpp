// Owner-visible capture-exclusion ordering probe (desktop reservation required).
//
// Shows one small solid-colour marker window on the input desktop and starts a
// fresh Windows.Graphics.Capture monitor session exactly like the product
// (CreateForMonitor, 2-buffer free-threaded pool, first frame). Only the number
// of exact marker-coloured pixels inside the marker rectangle is kept; no image,
// pixel or recognized text is written anywhere. The marker contains no text.
//
// Cases per trial:
//   positive          WDA_NONE window composed (two DwmFlush calls), then capture
//   new_excluded      created hidden, WDA_EXCLUDEFROMCAPTURE, shown, capture with NO flush
//   steady_excluded   excluded window visible for several compositions, capture
//   none_to_excluded  composed WDA_NONE window -> EXCLUDE, capture with NO flush
//   none_to_excluded_flush  same, but one DwmFlush before capture
//   none_hidden       composed WDA_NONE window hidden, capture with NO flush
//   none_hidden_flush same, but one DwmFlush before capture
// Never reads Magnifier state; never sends input.
#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
constexpr std::uint8_t marker_r=0x12,marker_g=0xF0,marker_b=0x9A;
constexpr COLORREF marker=RGB(marker_r,marker_g,marker_b);
constexpr int side=256;
LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM w,LPARAM l){
    if(message==WM_ERASEBKGND){RECT r{};GetClientRect(window,&r);const auto brush=CreateSolidBrush(marker);FillRect(reinterpret_cast<HDC>(w),&r,brush);DeleteObject(brush);return 1;}
    return DefWindowProcW(window,message,w,l);
}
struct Probe {
    winrt::com_ptr<ID3D11Device> device;winrt::com_ptr<ID3D11DeviceContext> context;IDirect3DDevice rt{nullptr};
    HMONITOR monitor{};RECT bounds{};POINT origin{};
    Probe(){
        winrt::check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,context.put()));
        winrt::com_ptr<IInspectable> inspectable;winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(),inspectable.put()));
        rt=inspectable.as<IDirect3DDevice>();
        monitor=MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY);MONITORINFO info{sizeof(info)};GetMonitorInfoW(monitor,&info);bounds=info.rcMonitor;
        origin={bounds.left+(bounds.right-bounds.left-side)/2,bounds.top+(bounds.bottom-bounds.top-side)/2};
    }
    // Returns exact marker pixels in the marker rectangle of the first frame.
    long long capture(double& first_frame_ms){
        const auto interop=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};winrt::check_hresult(interop->CreateForMonitor(monitor,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(item)));
        auto pool=Direct3D11CaptureFramePool::CreateFreeThreaded(rt,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,item.Size());
        const auto event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        auto token=pool.FrameArrived([event](auto&&,auto&&){SetEvent(event);});
        auto session=pool.CreateCaptureSession(item);session.IsCursorCaptureEnabled(false);
        const auto began=std::chrono::steady_clock::now();session.StartCapture();
        Direct3D11CaptureFrame frame{nullptr};
        while(!(frame=pool.TryGetNextFrame())){if(WaitForSingleObject(event,5000)!=WAIT_OBJECT_0)throw std::runtime_error("no frame");}
        first_frame_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count();
        winrt::com_ptr<ID3D11Texture2D> source;
        winrt::check_hresult(frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>()->GetInterface(__uuidof(ID3D11Texture2D),source.put_void()));
        D3D11_TEXTURE2D_DESC desc{};desc.Width=side;desc.Height=side;desc.MipLevels=1;desc.ArraySize=1;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;
        desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;winrt::com_ptr<ID3D11Texture2D> staging;winrt::check_hresult(device->CreateTexture2D(&desc,nullptr,staging.put()));
        const D3D11_BOX box{static_cast<UINT>(origin.x-bounds.left),static_cast<UINT>(origin.y-bounds.top),0,static_cast<UINT>(origin.x-bounds.left+side),static_cast<UINT>(origin.y-bounds.top+side),1};
        context->CopySubresourceRegion(staging.get(),0,0,0,0,source.get(),0,&box);
        frame.Close();session.Close();pool.FrameArrived(token);pool.Close();CloseHandle(event);
        D3D11_MAPPED_SUBRESOURCE mapped{};winrt::check_hresult(context->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));
        long long count{};
        for(int y=0;y<side;++y){const auto* row=reinterpret_cast<const std::uint8_t*>(mapped.pData)+static_cast<size_t>(y)*mapped.RowPitch;
            for(int x=0;x<side;++x){const auto* p=row+x*4;count+=p[0]==marker_b && p[1]==marker_g && p[2]==marker_r;}}
        context->Unmap(staging.get(),0);return count;
    }
    HWND window(DWORD affinity){
        const auto w=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"OkuReadExclusionProbeMarker",L"",WS_POPUP,origin.x,origin.y,side,side,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!w || !SetWindowDisplayAffinity(w,affinity))throw std::runtime_error("marker window");return w;
    }
};
void pump(){MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}}
}
int wmain(int argc,wchar_t** argv){
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const int trials=argc>1?_wtoi(argv[1]):20;
    HDESK input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);wchar_t name[128]{};DWORD needed{};
    if(!input || !GetUserObjectInformationW(input,UOI_NAME,name,sizeof(name),&needed) || std::wstring(name)!=L"Default"){std::printf("{\"event\":\"exclusion_probe\",\"passed\":false,\"reason\":\"input desktop unavailable\"}\n");return 3;}
    CloseDesktop(input);
    WNDCLASSW c{};c.lpfnWndProc=procedure;c.hInstance=GetModuleHandleW(nullptr);c.lpszClassName=L"OkuReadExclusionProbeMarker";RegisterClassW(&c);
    try{
        Probe probe;
        const auto composed=[&](HWND w,DWORD affinity){(void)affinity;ShowWindow(w,SW_SHOWNOACTIVATE);UpdateWindow(w);pump();DwmFlush();DwmFlush();pump();};
        for(int t=0;t<trials;++t){
            const char* names[]{"positive","new_excluded","steady_excluded","none_to_excluded","none_to_excluded_flush","none_hidden","none_hidden_flush"};
            for(int k=0;k<7;++k){
                double ms{};long long pixels{};HWND w{};
                switch(k){
                case 0:w=probe.window(WDA_NONE);composed(w,WDA_NONE);pixels=probe.capture(ms);break;
                case 1:w=probe.window(WDA_EXCLUDEFROMCAPTURE);ShowWindow(w,SW_SHOWNOACTIVATE);UpdateWindow(w);pixels=probe.capture(ms);break;
                case 2:w=probe.window(WDA_EXCLUDEFROMCAPTURE);composed(w,WDA_EXCLUDEFROMCAPTURE);pixels=probe.capture(ms);break;
                case 3:w=probe.window(WDA_NONE);composed(w,WDA_NONE);SetWindowDisplayAffinity(w,WDA_EXCLUDEFROMCAPTURE);pixels=probe.capture(ms);break;
                case 4:w=probe.window(WDA_NONE);composed(w,WDA_NONE);SetWindowDisplayAffinity(w,WDA_EXCLUDEFROMCAPTURE);DwmFlush();pixels=probe.capture(ms);break;
                case 5:w=probe.window(WDA_NONE);composed(w,WDA_NONE);ShowWindow(w,SW_HIDE);pixels=probe.capture(ms);break;
                case 6:w=probe.window(WDA_NONE);composed(w,WDA_NONE);ShowWindow(w,SW_HIDE);DwmFlush();pixels=probe.capture(ms);break;
                }
                DestroyWindow(w);pump();DwmFlush();
                std::printf("{\"event\":\"exclusion_probe_case\",\"trial\":%d,\"case\":\"%s\",\"marker_pixels\":%lld,\"total_pixels\":%d,\"first_frame_ms\":%.3f}\n",t,names[k],pixels,side*side,ms);std::fflush(stdout);
            }
        }
    }catch(const std::exception& e){std::printf("{\"event\":\"exclusion_probe\",\"passed\":false,\"reason\":\"%s\"}\n",e.what());return 1;}
    catch(const winrt::hresult_error& e){std::printf("{\"event\":\"exclusion_probe\",\"passed\":false,\"hresult\":%d}\n",static_cast<int>(e.code()));return 1;}
    std::printf("{\"event\":\"exclusion_probe\",\"completed\":true,\"images_saved\":false}\n");return 0;
}
