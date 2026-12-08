#pragma once
#include "process.hpp"
#include "isolated_desktop.hpp"
#include <commctrl.h>

namespace okuread::native_app {
inline constexpr UINT private_paint_message=WM_APP+143,private_image_message=WM_APP+153;
// Observe actual Win32 control mutations independently of the refresh policy.
// This observer is installed only by the guarded private-desktop runtime.
inline LRESULT CALLBACK private_toolbar_changes(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data){
    const auto root=reinterpret_cast<HWND>(data);
    const bool status=GetDlgCtrlID(window)==1004;
    if(message==WM_SETTEXT || (!status && (message==WM_ENABLE || message==BM_SETCHECK))){
        const auto* name=status?L"OkuRead.Test.StatusChanges":L"OkuRead.Test.ButtonChanges";
        const auto count=reinterpret_cast<UINT_PTR>(GetPropW(root,name));
        SetPropW(root,name,reinterpret_cast<HANDLE>(count+1));
    }
    if(message==WM_NCDESTROY)RemoveWindowSubclass(window,private_toolbar_changes,id);
    return DefSubclassProc(window,message,wp,lp);
}
inline void private_watch_toolbar(HWND root){
    require(okuread::prototype::on_isolated_test_desktop(),"Toolbar observer refused the input desktop.");
    for(const auto id:{1004,1013,1005,1009,1003,1010,1007,1014,1002}){
        const auto child=GetDlgItem(root,id);require(child!=nullptr,"Toolbar observer control missing.");
        require(SetWindowSubclass(child,private_toolbar_changes,1,reinterpret_cast<DWORD_PTR>(root))!=FALSE,
                "Toolbar observer could not attach.");
    }
}
// A same-process WM_PRINT oracle; HDC values from another process are not a
// paint oracle. This entry refuses the input desktop and publishes counts only.
inline unsigned private_ink(HWND target,COLORREF bg,COLORREF fg){
    RECT area{};require(GetClientRect(target,&area)!=FALSE,"Private paint bounds missing.");const int width=area.right,height=area.bottom;
    require(width>4 && height>4 && std::uint64_t(width)*height<16000000,"Private paint area invalid.");
    const auto dc=CreateCompatibleDC(nullptr);BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* pixels{};const auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);require(dc && bitmap && pixels,"Private paint allocation failed.");const auto old=SelectObject(dc,bitmap);
    const unsigned background=(GetRValue(bg)<<16)|(GetGValue(bg)<<8)|GetBValue(bg),foreground=(GetRValue(fg)<<16)|(GetGValue(fg)<<8)|GetBValue(fg);
    std::fill_n(static_cast<unsigned*>(pixels),std::size_t(width)*height,background);
    SendMessageW(target,WM_PRINT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_ERASEBKGND);GdiFlush();unsigned count{};
    for(int y=2;y<height-2;++y)for(int x=2;x<width-GetSystemMetrics(SM_CXVSCROLL)-3;++x){
        const auto pixel=static_cast<unsigned*>(pixels)[std::size_t(y)*width+x]&0xffffffU;
        unsigned distance{};for(int shift:{0,8,16})distance+=static_cast<unsigned>(std::abs(static_cast<int>((pixel>>shift)&255)-static_cast<int>((foreground>>shift)&255)));
        count+=distance<48 && foreground!=background;
    }
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);return count;
}
inline void private_paint(HWND root,int child){
    require(okuread::prototype::on_isolated_test_desktop(),"Private paint refused the input desktop.");
    const auto target=GetDlgItem(root,child);require(target!=nullptr,"Private paint target missing.");
    const auto positive=CreateWindowExW(0,L"STATIC",L"Paint method positive",WS_CHILD|SS_LEFT,0,0,300,64,root,nullptr,GetModuleHandleW(nullptr),nullptr);
    const auto blank=CreateWindowExW(0,L"STATIC",L"",WS_CHILD|SS_LEFT,0,0,300,64,root,nullptr,GetModuleHandleW(nullptr),nullptr);
    require(positive && blank,"Private paint controls failed.");
    // The application paints its own palette; the oracle compares against it.
    const auto color=[&](const wchar_t* name,int fallback){const auto value=reinterpret_cast<UINT_PTR>(GetPropW(root,name));return value?static_cast<COLORREF>(value&0xffffffU):GetSysColor(fallback);};
    const auto bg=color(L"OkuRead.Test.WindowColor",COLOR_WINDOW),fg=color(L"OkuRead.Test.TextColor",COLOR_WINDOWTEXT);
    const auto on=private_ink(positive,bg,fg),off=private_ink(blank,bg,fg),pixels=private_ink(target,bg,fg);DestroyWindow(positive);DestroyWindow(blank);
    SetPropW(root,L"OkuRead.Test.PaintPositive",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(on)));
    SetPropW(root,L"OkuRead.Test.PaintBlank",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(off)));
    SetPropW(root,L"OkuRead.Test.PaintPixels",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(pixels)));
    SetPropW(root,L"OkuRead.Test.PaintVerified",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(on>8 && off==0)));
}
// Own-window design evidence only: WM_PRINT of OkuRead's own client area, never
// a screen capture. It refuses the input desktop and needs a directory argument.
inline void private_window_image(HWND window,const std::filesystem::path& path){
    require(okuread::prototype::on_isolated_test_desktop(),"Private image refused the input desktop.");
    // Render the client and its children explicitly in client coordinates.
    // This excludes native caption/frame pixels instead of inventing them.
    RECT area{};require(GetClientRect(window,&area)!=FALSE,"Private image bounds missing.");
    const int width=area.right,height=area.bottom;require(width>0 && height>0 && std::uint64_t(width)*height<64000000,"Private image area invalid.");
    const auto dc=CreateCompatibleDC(nullptr);BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* pixels{};const auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);require(dc && bitmap && pixels,"Private image allocation failed.");const auto old=SelectObject(dc,bitmap);
    SendMessageW(window,WM_ERASEBKGND,reinterpret_cast<WPARAM>(dc),0);
    SendMessageW(window,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_ERASEBKGND);
    for(auto child=GetWindow(window,GW_CHILD);child;child=GetWindow(child,GW_HWNDNEXT))if(IsWindowVisible(child)){
        RECT box{};GetWindowRect(child,&box);MapWindowPoints(nullptr,window,reinterpret_cast<POINT*>(&box),2);
        const auto saved=SaveDC(dc);IntersectClipRect(dc,box.left,box.top,box.right,box.bottom);SetViewportOrgEx(dc,box.left,box.top,nullptr);
        SendMessageW(child,WM_PRINT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_ERASEBKGND|PRF_CHILDREN);RestoreDC(dc,saved);
    }
    GdiFlush();
    const auto bytes=std::size_t(width)*height*4;BITMAPFILEHEADER file{};file.bfType=0x4d42;file.bfOffBits=sizeof(file)+sizeof(info.bmiHeader);file.bfSize=static_cast<DWORD>(file.bfOffBits+bytes);
    const auto output=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);require(output!=INVALID_HANDLE_VALUE,"Private image file failed.");DWORD wrote{};
    WriteFile(output,&file,sizeof(file),&wrote,nullptr);WriteFile(output,&info.bmiHeader,sizeof(info.bmiHeader),&wrote,nullptr);WriteFile(output,pixels,static_cast<DWORD>(bytes),&wrote,nullptr);CloseHandle(output);
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
}
// Design evidence for the tray menu: the open popup menu prints itself (WM_PRINT),
// frame included. Private desktop only; never a screen capture.
inline bool private_menu_image(HWND menu,const std::filesystem::path& path){
    require(okuread::prototype::on_isolated_test_desktop(),"Private image refused the input desktop.");
    RECT area{};if(!menu || !GetWindowRect(menu,&area))return false;
    const int width=area.right-area.left,height=area.bottom-area.top;if(width<=0 || height<=0 || std::uint64_t(width)*height>=64000000)return false;
    const auto dc=CreateCompatibleDC(nullptr);BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* pixels{};const auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);if(!dc || !bitmap || !pixels)return false;const auto old=SelectObject(dc,bitmap);
    SendMessageW(menu,WM_PRINT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_NONCLIENT|PRF_ERASEBKGND|PRF_CHILDREN);GdiFlush();
    const auto bytes=std::size_t(width)*height*4;BITMAPFILEHEADER file{};file.bfType=0x4d42;file.bfOffBits=sizeof(file)+sizeof(info.bmiHeader);file.bfSize=static_cast<DWORD>(file.bfOffBits+bytes);
    const auto output=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);bool saved{};
    if(output!=INVALID_HANDLE_VALUE){DWORD wrote{};saved=WriteFile(output,&file,sizeof(file),&wrote,nullptr) && WriteFile(output,&info.bmiHeader,sizeof(info.bmiHeader),&wrote,nullptr) && WriteFile(output,pixels,static_cast<DWORD>(bytes),&wrote,nullptr);CloseHandle(output);}
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);return saved;
}
} // namespace okuread::native_app
