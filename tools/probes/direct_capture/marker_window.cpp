#include "marker_window.hpp"
#include "markers.hpp"
#include <windowsx.h>
#include <algorithm>
#include <stdexcept>
#include <iostream>

namespace { constexpr UINT change_generation=WM_APP+41,internal_stop=WM_APP+42; }

LRESULT CALLBACK MarkerWindow::procedure(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* owner=reinterpret_cast<MarkerWindow*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if(message==WM_NCCREATE) {
        owner=static_cast<MarkerWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(owner));
    }
    if(!owner)return DefWindowProcW(hwnd,message,wp,lp);
    if(message==internal_stop){DestroyWindow(hwnd);return 0;}
    if(message==change_generation) {
        owner->fill(static_cast<unsigned>(wp));
        InvalidateRect(hwnd,nullptr,FALSE);UpdateWindow(hwnd);
        owner->update_ok_=true;SetEvent(owner->updated_.get());return 0;
    }
    if(message==WM_ACTIVATE && LOWORD(wp)!=WA_INACTIVE)SetFocus(GetDlgItem(hwnd,1));
    if(message==WM_PAINT) {
        PAINTSTRUCT paint{};const auto dc=BeginPaint(hwnd,&paint);
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=owner->width_;info.bmiHeader.biHeight=-owner->height_;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        SetDIBitsToDevice(dc,0,0,static_cast<DWORD>(owner->width_),static_cast<DWORD>(owner->height_),0,0,0,
            static_cast<UINT>(owner->height_),owner->pixels_.data(),&info,DIB_RGB_COLORS);
        EndPaint(hwnd,&paint);return 0;
    }
    if((message==WM_KEYDOWN && wp==VK_ESCAPE) || message==WM_CLOSE ||
        (message==WM_COMMAND && LOWORD(wp)==1)) {
        if(owner->owner_abort_)owner->owner_abort_->store(true);
        DestroyWindow(hwnd);return 0;
    }
    if(message==WM_DESTROY)PostQuitMessage(0);
    if(message==WM_NCDESTROY) {
        owner->window_=nullptr;owner->update_ok_=false;SetEvent(owner->updated_.get());
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}
MarkerWindow::MarkerWindow(const RECT& rect,unsigned generation,MarkerVisibility visibility,std::atomic<bool>* ownerAbort)
    : owner_abort_(ownerAbort),width_(rect.right-rect.left),height_(rect.bottom-rect.top) {
    if(width_<=0 || height_<=0)throw std::invalid_argument("Invalid marker monitor.");
    updated_.attach(CreateEventW(nullptr,TRUE,FALSE,nullptr));winrt::check_bool(static_cast<bool>(updated_));
    std::promise<void> ready;auto result=ready.get_future();
    thread_=std::jthread([this,rect,generation,visibility,signal=std::move(ready)]() mutable { run(rect,generation,visibility,std::move(signal)); });
    result.get();
}
void MarkerWindow::run(RECT rect,unsigned generation,MarkerVisibility visibility,std::promise<void> ready) noexcept {
  bool announced=false,apartment=false;
  try {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    apartment=true;
    pixels_.resize(static_cast<size_t>(width_)*height_);
    fill(generation);
    WNDCLASSEXW type{};type.cbSize=sizeof(type);type.lpfnWndProc=procedure;type.hInstance=GetModuleHandleW(nullptr);
    type.lpszClassName=L"OkuRead.SourceMarkers";type.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    if(!RegisterClassExW(&type) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)throw std::runtime_error("Marker class creation failed.");
    const bool visible=visibility==MarkerVisibility::desktop;
    const auto window=CreateWindowExW(visible?(WS_EX_TOPMOST|WS_EX_NOACTIVATE|WS_EX_APPWINDOW):0,type.lpszClassName,
        L"OkuRead source test. Coordinate-coded pattern. Close test button; Escape closes when focused.",
        WS_POPUP|WS_CLIPCHILDREN,rect.left,rect.top,width_,height_,visible?nullptr:HWND_MESSAGE,nullptr,type.hInstance,this);
    window_=window;
    if(!window)throw std::runtime_error("Marker window creation failed.");
    int controlHeight=height_/16;if(controlHeight<1)controlHeight=1;
    int controlWidth=controlHeight*6;if(controlWidth>width_)controlWidth=width_;
    const auto button=CreateWindowExW(0,L"BUTTON",L"Close source test",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_PUSHBUTTON,
        (width_-controlWidth)/2,(height_-controlHeight)/2,controlWidth,controlHeight,window,reinterpret_cast<HMENU>(1),type.hInstance,nullptr);
    if(!button){DestroyWindow(window);throw std::runtime_error("Accessible Close control creation failed.");}
    NONCLIENTMETRICSW metrics{};metrics.cbSize=sizeof(metrics);
    if(SystemParametersInfoW(SPI_GETNONCLIENTMETRICS,sizeof(metrics),&metrics,0)) {
        metrics.lfMessageFont.lfHeight=-std::max(1,controlHeight/3);
        font_=CreateFontIndirectW(&metrics.lfMessageFont);
    }
    SendMessageW(button,WM_SETFONT,reinterpret_cast<WPARAM>(font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT)),TRUE);
    if(visibility==MarkerVisibility::desktop)ShowWindow(window,SW_SHOWNOACTIVATE);
    UpdateWindow(window);ready.set_value();announced=true;
    MSG message{};
    while(GetMessageW(&message,nullptr,0,0)>0) {
        const auto active=window_.load();
        if(message.message==WM_KEYDOWN && message.wParam==VK_ESCAPE) {
            if(owner_abort_)owner_abort_->store(true);
            if(active)DestroyWindow(active);continue;
        }
        if(active && IsDialogMessageW(active,&message))continue;
        TranslateMessage(&message);DispatchMessageW(&message);
    }
  } catch(...) {
    if(!announced)ready.set_exception(std::current_exception());
    else std::cerr << "{\"event\":\"source_ui_thread_failed\"}\n" << std::flush;
    if(const auto window=window_.load())DestroyWindow(window);
  }
  if(font_){DeleteObject(font_);font_=nullptr;}
  if(apartment)winrt::uninit_apartment();
}
void MarkerWindow::fill(unsigned generation) {
    for(int y=0;y<height_;++y)for(int x=0;x<width_;++x) {
        const auto p=marker_pixel(static_cast<unsigned>(x),static_cast<unsigned>(y),generation);
        pixels_[static_cast<size_t>(y)*width_+x]=static_cast<std::uint32_t>(p.b) | (static_cast<std::uint32_t>(p.g)<<8) |
            (static_cast<std::uint32_t>(p.r)<<16) | 0xff000000U;
    }
}
void MarkerWindow::set_generation(unsigned generation) {
    const std::lock_guard lock(command_mutex_);
    const auto window=window_.load();
    if(!window || command_faulted_)throw std::runtime_error("Source test closed or command unavailable.");
    update_ok_=false;ResetEvent(updated_.get());
    if(!PostMessageW(window,change_generation,generation,0))throw std::runtime_error("Source update could not be queued.");
    if(WaitForSingleObject(updated_.get(),5000)!=WAIT_OBJECT_0 || !update_ok_.load() || !open()) {
        command_faulted_=true;throw std::runtime_error("Source update did not complete; rejecting future commands.");
    }
}
void MarkerWindow::close() noexcept {
    if(const auto window=window_.load())PostMessageW(window,internal_stop,0,0);
    if(thread_.joinable())thread_.join();
}
void MarkerWindow::request_owner_close() noexcept {
    if(const auto window=window_.load())PostMessageW(window,WM_CLOSE,0,0);
}
MarkerWindow::~MarkerWindow(){close();}
