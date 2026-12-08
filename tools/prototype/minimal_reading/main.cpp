// One generated-text window. No Qt, OCR, capture, tray, settings, hotkeys,
// screenshot exclusion or custom text provider. Native RichEdit is the
// selectable/focusable UIA text baseline. Private checks use another process.
#include "isolated_desktop.hpp"
#include "fixture_content.hpp"
#include "private_window_checks.hpp"
#include <windows.h>
#include <richedit.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cwctype>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr wchar_t class_name[]=L"OkuReadSingleReadingOverlay-v1";
constexpr unsigned text_id=1001,close_id=1002;
constexpr unsigned paint_message=WM_APP+51,blank_control_message=WM_APP+52,present_message=WM_APP+53,points_message=WM_APP+54,replace_message=WM_APP+55;
using okuread::reading_fixture::Document;
using okuread::reading_fixture::generated;
void require(bool okay,const char* reason) { if(!okay)throw std::runtime_error(reason); }
struct Handle { HANDLE value{};~Handle() { if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value); } };
struct Bstr { BSTR value{};~Bstr() { SysFreeString(value); } };
struct Array { SAFEARRAY* value{};~Array() { if(value)SafeArrayDestroy(value); } };
using winrt::com_ptr;
bool paint_ink(HWND child);
std::wstring normalized(std::wstring value) { std::wstring result;for(size_t i=0;i<value.size();++i) { if(value[i]==L'\r') { result+=L'\n';if(i+1<value.size() && value[i+1]==L'\n')++i; }else result+=value[i]; }while(!result.empty() && iswspace(result.back()))result.pop_back();return result; }
std::wstring text(IUIAutomationTextRange* range) { Bstr result;winrt::check_hresult(range->GetText(-1,&result.value));return result.value?normalized({result.value,SysStringLen(result.value)}):L""; }
struct Options { bool check{},fixture{},reserved{},overlay{},transparent{},ocr_stdin{},private_inspect{},inventory{},fake_root{},callback_fault{};int points{32};DWORD inspect{};std::wstring content{L"sentence"}; };
Options options(int argc,wchar_t** argv) {
    Options result;
    for(int i=1;i<argc;++i) {
        const std::wstring_view flag(argv[i]);
        if(flag==L"--private-check")result.check=true;
        else if(flag==L"--private-fixture")result.fixture=true;
        else if(flag==L"--desktop-reserved")result.reserved=true;
        else if(flag==L"--overlay")result.overlay=true;
        else if(flag==L"--plain")result.overlay=false;
        else if(flag==L"--transparent")result.transparent=true;
        else if(flag==L"--content" && i+1<argc) { result.content=argv[++i];require(result.content==L"sentence" || result.content==L"passage" || result.content==L"unicode" || result.content==L"long","Unknown generated content case."); }
        else if(flag==L"--ocr-stdin")result.ocr_stdin=true;
        else if(flag==L"--private-inspect")result.private_inspect=true;
        else if(flag==L"--fake-input-root")result.fake_root=true;
        else if(flag==L"--callback-fault")result.callback_fault=true;
        else if(flag==L"--private-inventory-pid" && i+1<argc) { size_t used{};const std::wstring value(argv[++i]);result.inspect=std::stoul(value,&used);result.inventory=true;require(used==value.size() && result.inspect,"Invalid own inventory PID."); }
        else if(flag==L"--points" && i+1<argc) { size_t used{};const std::wstring value(argv[++i]);result.points=std::stoi(value,&used);require(used==value.size() && result.points>=12 && result.points<=72,"Invalid font size."); }
        else if(flag==L"--inspect-pid" && i+1<argc) { size_t used{};const std::wstring value(argv[++i]);result.inspect=std::stoul(value,&used);require(used==value.size() && result.inspect,"Invalid own diagnostic PID."); }
        else throw std::runtime_error("Unknown diagnostic argument.");
    }
    require(static_cast<int>(result.check)+result.fixture+result.reserved+(result.inspect!=0)==1,"Choose exactly one launch/check mode.");require(!result.transparent || result.overlay,"Transparent presentation requires the overlay style.");require(!result.private_inspect || result.inspect,"Private inspection needs an own PID.");return result;
}
struct Window {
    HWND root{},edit{},close{},fake{};HFONT font{},button_font{};Options config;int margin{},button_height{};
    unsigned generation{};Document document;
    HDC surface_dc{};HBITMAP surface_bitmap{};HGDIOBJ surface_old{};unsigned* surface_pixels{};int surface_width{},surface_height{};
    bool present_queued{},presenting{};unsigned presents{},present_failures{};
    Window(Options value,Document data):config(std::move(value)),document(std::move(data)) { }
    const std::wstring& native_text() const { return document.value; }
    ~Window() { if(fake && IsWindow(fake))DestroyWindow(fake);if(root && IsWindow(root))DestroyWindow(root);release_surface();if(font)DeleteObject(font);if(button_font)DeleteObject(button_font); }
    void release_surface() {
        if(surface_dc && surface_old)SelectObject(surface_dc,surface_old);if(surface_bitmap)DeleteObject(surface_bitmap);if(surface_dc)DeleteDC(surface_dc);
        surface_dc=nullptr;surface_bitmap=nullptr;surface_old=nullptr;surface_pixels=nullptr;surface_width=surface_height=0;
    }
    void queue_present() {
        if(config.transparent && root && edit && close && !present_queued && !presenting)present_queued=PostMessageW(root,present_message,0,0)!=FALSE;
    }
    static LRESULT CALLBACK child_procedure(HWND child,UINT message,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR context) noexcept {
        auto& self=*reinterpret_cast<Window*>(context);if(message==WM_NCDESTROY)RemoveWindowSubclass(child,child_procedure,id);
        const auto result=DefSubclassProc(child,message,wp,lp);
        try { if(message==WM_PAINT || message==WM_NCPAINT || message==WM_SETFOCUS || message==WM_KILLFOCUS || message==WM_KEYUP || message==WM_LBUTTONUP || message==WM_MOUSEWHEEL || message==EM_EXSETSEL || message==EM_SETSEL || message==EM_SCROLL || message==WM_VSCROLL) { self.word_points();self.queue_present(); } }
        catch(...) { ShowWindow(self.root,SW_HIDE);PostQuitMessage(1); }
        return result;
    }
    void present() {
        if(!config.transparent || presenting || !root || !edit || !close)return;
        presenting=true;present_queued=false;LARGE_INTEGER begin{},frequency{};QueryPerformanceCounter(&begin);QueryPerformanceFrequency(&frequency);
        // Some native UIA bottom-aligned scrolls leave only the top edge of
        // the selected final line visible. Preserve the native provider and
        // nudge a partially visible selected line by one native line before
        // painting. A selection fully offscreen does not pull the viewport
        // back while the user browses elsewhere.
        CHARRANGE active_selection{};SendMessageW(edit,EM_EXGETSEL,0,reinterpret_cast<LPARAM>(&active_selection));
        if(active_selection.cpMax>active_selection.cpMin) {
            POINTL selected_end{};SendMessageW(edit,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&selected_end),active_selection.cpMax-1);
            const auto dc=GetDC(edit);const auto old=SelectObject(dc,font);TEXTMETRICW line{};GetTextMetricsW(dc,&line);SelectObject(dc,old);ReleaseDC(edit,dc);
            RECT viewport{};GetClientRect(edit,&viewport);
            if(selected_end.y>=0 && selected_end.y<viewport.bottom && selected_end.y+line.tmHeight>viewport.bottom)SendMessageW(edit,EM_LINESCROLL,0,1);
        }
        RECT area{};GetClientRect(root,&area);const int width=area.right,height=area.bottom;
        if(width<1 || height<1) { presenting=false;return; }
        if(width!=surface_width || height!=surface_height) {
            release_surface();BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
            surface_dc=CreateCompatibleDC(nullptr);void* pixels{};surface_bitmap=CreateDIBSection(surface_dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
            if(!surface_dc || !surface_bitmap) { ++present_failures;presenting=false;return; }
            surface_old=SelectObject(surface_dc,surface_bitmap);surface_pixels=static_cast<unsigned*>(pixels);surface_width=width;surface_height=height;
        }
        FillRect(surface_dc,&area,GetSysColorBrush(COLOR_WINDOW));
        const auto child_rect=[&](HWND child) { RECT r{};GetClientRect(child,&r);MapWindowPoints(child,root,reinterpret_cast<POINT*>(&r),2);return r; };
        const RECT text_area=child_rect(edit),button_area=child_rect(close);
        RECT text_outer{};GetWindowRect(edit,&text_outer);MapWindowPoints(nullptr,root,reinterpret_cast<POINT*>(&text_outer),2);
        for(const auto child:{edit,close}) {
            const auto r=child==edit?text_outer:child_rect(child);const auto saved=SaveDC(surface_dc);SetViewportOrgEx(surface_dc,r.left,r.top,nullptr);IntersectClipRect(surface_dc,0,0,r.right-r.left,r.bottom-r.top);
            SendMessageW(child,WM_PRINT,reinterpret_cast<WPARAM>(surface_dc),PRF_CLIENT|PRF_NONCLIENT|PRF_ERASEBKGND|PRF_CHILDREN);RestoreDC(surface_dc,saved);
        }
        GdiFlush();
        // Keep selection colors exactly as the native control painted them.
        // An unselected background is removed from the visual surface only;
        // the original visible RichEdit HWND remains the UIA text provider.
        CHARRANGE selection{};SendMessageW(edit,EM_EXGETSEL,0,reinterpret_cast<LPARAM>(&selection));std::vector<RECT> selected;
        const auto text_dc=GetDC(edit);const auto old=SelectObject(text_dc,font);TEXTMETRICW metrics{};GetTextMetricsW(text_dc,&metrics);SelectObject(text_dc,old);ReleaseDC(edit,text_dc);
        // Selection costs are bounded by visible native lines, not the number
        // of characters in a long selected document.
        const auto first_line=static_cast<LONG>(SendMessageW(edit,EM_GETFIRSTVISIBLELINE,0,0));
        const auto line_count=static_cast<LONG>(SendMessageW(edit,EM_GETLINECOUNT,0,0));
        const auto visible_limit=(text_area.bottom-text_area.top)/std::max<LONG>(1,metrics.tmHeight)+2;
        for(LONG line=first_line;line<std::min(line_count,first_line+visible_limit);++line) {
            const auto start=static_cast<LONG>(SendMessageW(edit,EM_LINEINDEX,line,0));
            const auto after=line+1<line_count?static_cast<LONG>(SendMessageW(edit,EM_LINEINDEX,line+1,0)):static_cast<LONG>(document.value.size());
            const auto a_index=std::max(start,selection.cpMin),b_index=std::min(after,selection.cpMax);if(a_index>=b_index)continue;
            POINTL a{},b{};SendMessageW(edit,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&a),a_index);SendMessageW(edit,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&b),b_index);
            const auto right=b.y==a.y?b.x:text_area.right-text_area.left;
            selected.push_back({text_area.left+a.x,text_area.top+a.y,text_area.left+right,text_area.top+a.y+metrics.tmHeight});
        }
        const auto background=GetSysColor(COLOR_WINDOW),foreground=GetSysColor(COLOR_WINDOWTEXT);
        const std::array<int,3> bg{GetBValue(background),GetGValue(background),GetRValue(background)},fg{GetBValue(foreground),GetGValue(foreground),GetRValue(foreground)};
        unsigned clear{},hit{},opaque_text{};
        for(int y=0;y<height;++y) {
        LONG selected_left=width,selected_right{};for(const auto& r:selected)if(y>=r.top && y<r.bottom) { selected_left=std::min(selected_left,r.left);selected_right=std::max(selected_right,r.right); }
        for(int x=0;x<width;++x) {
            const POINT point{x,y};auto& pixel=surface_pixels[y*width+x];const auto rgb=pixel&0xffffff;
            if(PtInRect(&button_area,point)) { pixel=0xff000000|rgb;continue; }
            if(PtInRect(&text_outer,point) && !PtInRect(&text_area,point)) { pixel=0xff000000|rgb;continue; }
            if(!PtInRect(&text_area,point)) { pixel=0;++clear;continue; }
            const bool selection_pixel=x>=selected_left && x<selected_right;
            if(selection_pixel) { pixel=0xff000000|rgb;continue; }
            int coverage{};for(unsigned c=0;c<3;++c)if(fg[c]!=bg[c])coverage=std::max(coverage,std::abs(static_cast<int>((rgb>>(8*c))&255)-bg[c])*255/std::abs(fg[c]-bg[c]));
            coverage=std::clamp(coverage,0,255);opaque_text+=coverage>=200;
            // Alpha zero would also make word gaps miss native hit testing.
            // Alpha 1/255 keeps the reading target at every word position,
            // while the surrounding panel is fully transparent (alpha zero).
            const unsigned alpha=static_cast<unsigned>(std::max(1,coverage));hit+=alpha==1;
            pixel=(alpha<<24)|(static_cast<unsigned>(fg[2])*alpha/255<<16)|(static_cast<unsigned>(fg[1])*alpha/255<<8)|(static_cast<unsigned>(fg[0])*alpha/255);
        } }
        RECT screen{};GetWindowRect(root,&screen);POINT destination{screen.left,screen.top},source{};SIZE size{width,height};BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
        const bool okay=UpdateLayeredWindow(root,nullptr,&destination,&size,surface_dc,&source,0,&blend,ULW_ALPHA)!=FALSE;if(okay)++presents;else ++present_failures;
        const auto property=[&](const wchar_t* key,unsigned long long value) { SetPropW(root,key,reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value))); };
        property(L"OkuReadSingle.Transparent",okay?1:0);property(L"OkuReadSingle.ClearPixels",clear);property(L"OkuReadSingle.HitPixels",hit);property(L"OkuReadSingle.OpaqueTextPixels",opaque_text);property(L"OkuReadSingle.Presents",presents);property(L"OkuReadSingle.PresentFailures",present_failures);
        LARGE_INTEGER end{};QueryPerformanceCounter(&end);property(L"OkuReadSingle.PresentUs",static_cast<unsigned long long>((end.QuadPart-begin.QuadPart)*1000000/frequency.QuadPart));
        presenting=false;
    }
    static LRESULT CALLBACK procedure(HWND handle,UINT message,WPARAM wp,LPARAM lp) noexcept {
        auto* self=reinterpret_cast<Window*>(GetWindowLongPtrW(handle,GWLP_USERDATA));
        if(message==WM_NCCREATE) { self=static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);self->root=handle;SetWindowLongPtrW(handle,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self)); }
        if(!self)return DefWindowProcW(handle,message,wp,lp);
        try { switch(message) {
        case WM_SIZE:if(self->edit)self->layout();break;
        case WM_MOVE:if(self->edit) { self->word_points();self->queue_present(); }break;
        case present_message:if(self->config.callback_fault)throw std::runtime_error("Private callback failure.");self->present();return 0;
        case WM_SETFOCUS:if(self->edit)SetFocus(self->edit);break;
        case paint_message:return paint_ink(self->edit)?1:0;
        case points_message:self->word_points();self->queue_present();return 1;
        case replace_message:
            if(!self->config.fixture)return 0;
            ++self->generation;self->document=generated(self->config.content,0,1,self->generation);
            if(!SetWindowTextW(self->edit,self->native_text().c_str()))return 0;
            self->apply_font();self->colors();self->word_points();self->queue_present();return 1;
        case blank_control_message:
            if(!self->config.fixture)return 0;
            SetWindowTextW(self->edit,L"");{ const bool empty=!paint_ink(self->edit);SetWindowTextW(self->edit,self->native_text().c_str());self->word_points();self->queue_present();return empty?1:0; }
        case WM_COMMAND:if(LOWORD(wp)==close_id) { SendMessageW(handle,WM_CLOSE,0,0);return 0; }break;
        case WM_CLOSE:ShowWindow(handle,SW_HIDE);DestroyWindow(handle);return 0;
        case WM_DESTROY:PostQuitMessage(0);return 0;
        case WM_SYSCOLORCHANGE:case WM_SETTINGCHANGE:if(self->edit)self->colors();break;
        case WM_DPICHANGED: {
            const auto r=reinterpret_cast<RECT*>(lp);SetWindowPos(handle,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);
            self->apply_font();self->layout();return 0;
        }
        case WM_NCDESTROY:
            self->root=nullptr;SetWindowLongPtrW(handle,GWLP_USERDATA,0);break;
        default:break;
        } }catch(...) { ShowWindow(handle,SW_HIDE);PostQuitMessage(1);return 0; }
        return DefWindowProcW(handle,message,wp,lp);
    }
    void colors() const {
        SendMessageW(edit,EM_SETBKGNDCOLOR,0,GetSysColor(COLOR_WINDOW));CHARFORMAT2W format{};format.cbSize=sizeof(format);format.dwMask=CFM_COLOR;format.crTextColor=GetSysColor(COLOR_WINDOWTEXT);
        SendMessageW(edit,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&format));SendMessageW(edit,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&format));InvalidateRect(root,nullptr,TRUE);
        const_cast<Window*>(this)->queue_present();
    }
    void apply_font() {
        const auto dpi=GetDpiForWindow(root);margin=MulDiv(14,static_cast<int>(dpi),96);button_height=MulDiv(40,static_cast<int>(dpi),96);
        const auto next=CreateFontW(-MulDiv(config.points,static_cast<int>(dpi),72),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        if(!next)return;SendMessageW(edit,WM_SETFONT,reinterpret_cast<WPARAM>(next),TRUE);if(font)DeleteObject(font);font=next;
        CHARFORMAT2W format{};format.cbSize=sizeof(format);format.dwMask=CFM_SIZE|CFM_FACE;format.yHeight=config.points*20;wcscpy_s(format.szFaceName,L"Segoe UI");
        SendMessageW(edit,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&format));SendMessageW(edit,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&format));
        const auto button_next=CreateFontW(-MulDiv(16,static_cast<int>(dpi),72),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,DEFAULT_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        if(button_next) { SendMessageW(close,WM_SETFONT,reinterpret_cast<WPARAM>(button_next),TRUE);if(button_font)DeleteObject(button_font);button_font=button_next; }
    }
    void word_points() const {
        if(!root || !edit || !font)return;
        RECT area{};GetClientRect(edit,&area);unsigned visible{};
        const auto dc=GetDC(edit);const auto old=SelectObject(dc,font);TEXTMETRICW metrics{};GetTextMetricsW(dc,&metrics);SelectObject(dc,old);ReleaseDC(edit,dc);
        const auto first_line=static_cast<LONG>(SendMessageW(edit,EM_GETFIRSTVISIBLELINE,0,0));
        const auto first_character=static_cast<int>(SendMessageW(edit,EM_LINEINDEX,first_line,0));
        for(size_t i=0;i<document.words.size() && visible<128;++i) {
            const auto& word=document.words[i];if(word.start<first_character)continue;
            POINTL start{},end{};SendMessageW(edit,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&start),word.start);
            auto next=word.start+(document.value[static_cast<size_t>(word.start)]>=0xd800 && document.value[static_cast<size_t>(word.start)]<=0xdbff?2:1);
            do { SendMessageW(edit,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&end),next);++next; }while(end.x<=start.x && end.y==start.y && next<=word.end);
            if(start.y>=area.bottom)break;
            if(start.y<0 || start.x<0 || start.y+metrics.tmHeight>area.bottom)continue;
            const auto glyph_width=end.y==start.y && end.x>start.x?end.x-start.x:std::max<LONG>(1,metrics.tmAveCharWidth);
            POINT point{start.x+glyph_width/2,start.y+metrics.tmHeight/2};if(point.x>=area.right)continue;ClientToScreen(edit,&point);
            const auto x=L"OkuReadSingle.PointX"+std::to_wstring(visible),y=L"OkuReadSingle.PointY"+std::to_wstring(visible),source=L"OkuReadSingle.WordIndex"+std::to_wstring(visible);
            SetPropW(root,x.c_str(),reinterpret_cast<HANDLE>(static_cast<INT_PTR>(point.x)));SetPropW(root,y.c_str(),reinterpret_cast<HANDLE>(static_cast<INT_PTR>(point.y)));
            SetPropW(root,source.c_str(),reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i)));++visible;
        }
        SetPropW(root,L"OkuReadSingle.PointCount",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(visible)));
        SetPropW(root,L"OkuReadSingle.Generation",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(generation)));
        POINTL last{};SendMessageW(edit,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&last),document.words.back().start);
        SetPropW(root,L"OkuReadSingle.LastY",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(last.y)));
        SetPropW(root,L"OkuReadSingle.EditHeight",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(area.bottom)));
        SetPropW(root,L"OkuReadSingle.FirstCharacter",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(first_character)));
        SetPropW(root,L"OkuReadSingle.FirstLine",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(first_line)));
    }
    void layout() const {
        RECT area{};GetClientRect(root,&area);const auto width=std::max<LONG>(1,area.right-2*margin),height=std::max<LONG>(1,area.bottom-3*margin-button_height);
        MoveWindow(edit,margin,margin,width,height,TRUE);MoveWindow(close,margin,area.bottom-margin-button_height,width,button_height,TRUE);
        if(config.overlay) { const auto region=CreateRoundRectRgn(0,0,area.right+1,area.bottom+1,margin,margin);if(region && !SetWindowRgn(root,region,TRUE))DeleteObject(region); }
        word_points();
        const_cast<Window*>(this)->queue_present();
    }
    void create() {
        static const auto rich=LoadLibraryExW(L"msftedit.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);require(rich!=nullptr,"System RichEdit unavailable.");
        WNDCLASSEXW type{sizeof(type)};type.lpfnWndProc=procedure;type.hInstance=GetModuleHandleW(nullptr);type.hCursor=LoadCursorW(nullptr,IDC_ARROW);type.hbrBackground=GetSysColorBrush(COLOR_WINDOW);type.lpszClassName=class_name;
        require(RegisterClassExW(&type)!=0 || GetLastError()==ERROR_CLASS_ALREADY_EXISTS,"Window class registration failed.");
        const auto ex=WS_EX_TOPMOST|WS_EX_APPWINDOW|(config.overlay?WS_EX_LAYERED:0);const auto style=(config.overlay?WS_POPUP|WS_SYSMENU:WS_OVERLAPPEDWINDOW)|WS_CLIPCHILDREN;
        root=CreateWindowExW(ex,class_name,L"OkuRead — one reading test",style,0,0,600,220,nullptr,nullptr,type.hInstance,this);require(root!=nullptr,"Single test window creation failed.");
        const auto scrolling=config.content!=L"sentence" || config.ocr_stdin?WS_VSCROLL:0;
        edit=CreateWindowExW(0,MSFTEDIT_CLASS,L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_MULTILINE|ES_AUTOVSCROLL|ES_READONLY|ES_NOHIDESEL|scrolling,0,0,1,1,root,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(text_id)),type.hInstance,nullptr);
        close=CreateWindowExW(0,L"BUTTON",config.ocr_stdin?L"&Close OCR test (screenshots allowed)":L"&Close test",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_PUSHBUTTON,0,0,1,1,root,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(close_id)),type.hInstance,nullptr);require(edit && close,"Native text or Close child creation failed.");
        if(config.transparent)for(const auto child:{edit,close})require(SetWindowSubclass(child,child_procedure,1,reinterpret_cast<DWORD_PTR>(this))!=FALSE,"Native transparent repaint observer failed.");
        require(SendMessageW(edit,EM_SETTEXTMODE,TM_PLAINTEXT,0)==0,"RichEdit plain text mode failed.");SendMessageW(edit,EM_SETUNDOLIMIT,0,0);SendMessageW(edit,EM_EXLIMITTEXT,0,524289);require(SetWindowTextW(edit,native_text().c_str())!=FALSE,"Text publication failed.");
        apply_font();colors();
        MONITORINFO monitor{sizeof(monitor)};require(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&monitor)!=FALSE,"Monitor work area unavailable.");
        const auto dc=GetDC(edit);const auto old=SelectObject(dc,font);TEXTMETRICW sizing{};GetTextMetricsW(dc,&sizing);
        const auto available=std::max<LONG>(1,monitor.rcWork.right-monitor.rcWork.left-4*margin);
        const auto text_width=config.content==L"sentence" && !config.ocr_stdin?available:std::min<LONG>(available,sizing.tmAveCharWidth*60);
        RECT measured{0,0,text_width,0};DrawTextW(dc,document.value.c_str(),-1,&measured,DT_CALCRECT|DT_WORDBREAK|DT_NOPREFIX);SelectObject(dc,old);ReleaseDC(edit,dc);
        // Native RichEdit has its own insets/layout; leave text padding rather
        // than fitting its width to DrawText's exact, different glyph extent.
        RECT size{0,0,std::max<LONG>(240,measured.right)+4*margin,std::min<LONG>(measured.bottom,sizing.tmHeight*12)+3*margin+button_height+margin/2};AdjustWindowRectExForDpi(&size,style,FALSE,ex,GetDpiForWindow(root));
        const auto width=std::min(size.right-size.left,monitor.rcWork.right-monitor.rcWork.left),height=std::min(size.bottom-size.top,monitor.rcWork.bottom-monitor.rcWork.top);
        require(SetWindowPos(root,HWND_TOPMOST,monitor.rcWork.left+(monitor.rcWork.right-monitor.rcWork.left-width)/2,monitor.rcWork.top+(monitor.rcWork.bottom-monitor.rcWork.top-height)/2,width,height,SWP_NOACTIVATE)!=FALSE,"Test window placement failed.");
        if(config.overlay && !config.transparent)require(SetLayeredWindowAttributes(root,0,255,LWA_ALPHA)!=FALSE,"Overlay opacity setup failed.");
        require(SetWindowDisplayAffinity(root,WDA_NONE)!=FALSE,"Generated test screenshot policy failed.");layout();
        // Verify the native control's actual last line, independently of the
        // GDI estimate, before exposing the test as ready.
        POINTL last{};SendMessageW(edit,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&last),static_cast<LPARAM>(document.value.size()-1));
        const auto text_dc=GetDC(edit);const auto text_old=SelectObject(text_dc,font);TEXTMETRICW metrics{};GetTextMetricsW(text_dc,&metrics);SelectObject(text_dc,text_old);ReleaseDC(edit,text_dc);
        RECT edit_area{},frame{};GetClientRect(edit,&edit_area);GetWindowRect(root,&frame);const auto additional=std::max<LONG>(0,last.y+metrics.tmHeight+margin/2-edit_area.bottom);
        if(additional && config.content==L"sentence" && !config.ocr_stdin) { const auto grown=std::min<LONG>(frame.bottom-frame.top+additional,monitor.rcWork.bottom-monitor.rcWork.top);SetWindowPos(root,nullptr,0,0,frame.right-frame.left,grown,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);layout(); }
        CHARRANGE start{0,0};SendMessageW(edit,EM_EXSETSEL,0,reinterpret_cast<LPARAM>(&start));
        if(config.transparent) { present();require(presents>0 && present_failures==0,"Transparent presentation failed."); }
        ShowWindow(root,SW_SHOWNORMAL);UpdateWindow(root);SetActiveWindow(root);SetFocus(edit);if(config.reserved)SetForegroundWindow(root);
        if(config.fake_root) {
            WNDCLASSEXW negative{sizeof(negative)};negative.lpfnWndProc=DefWindowProcW;negative.hInstance=type.hInstance;negative.lpszClassName=L"UAC_InputIndicatorOverlayWnd";
            require(RegisterClassExW(&negative)!=0,"Input-helper negative control registration failed.");
            fake=CreateWindowExW(WS_EX_NOACTIVATE,negative.lpszClassName,L"",WS_POPUP|WS_VISIBLE,0,0,75,75,nullptr,nullptr,type.hInstance,nullptr);require(fake!=nullptr,"Fake input-helper root failed.");
        }
        SetPropW(root,L"OkuReadSingle.Ready",reinterpret_cast<HANDLE>(1));
    }
    int run() {
        create();MSG message{};BOOL received{};
        while((received=GetMessageW(&message,nullptr,0,0))>0) {
            if(message.message==WM_KEYDOWN && message.wParam==VK_ESCAPE && (message.hwnd==root || IsChild(root,message.hwnd))) { SendMessageW(root,WM_CLOSE,0,0);continue; }
            if(!IsDialogMessageW(root,&message)) { TranslateMessage(&message);DispatchMessageW(&message); }
        }
        return received<0?2:static_cast<int>(message.wParam);
    }
};
HWND find(DWORD pid,unsigned& visible,unsigned& extra) {
    struct Sample { DWORD pid;HWND found{};unsigned visible{},extra{}; } sample{pid};
    EnumWindows([](HWND window,LPARAM data)->BOOL { auto& s=*reinterpret_cast<Sample*>(data);DWORD owner{};GetWindowThreadProcessId(window,&owner);if(owner!=s.pid || !IsWindowVisible(window))return TRUE;
        wchar_t name[128]{};GetClassNameW(window,name,128);
        // Match the existing desktop driver's module-qualified Windows input
        // helper classification, on the private desktop only. A class-name
        // lookalike from this EXE must still fail inventory.
        const bool system_indicator=okuread::reading_fixture::private_input_helper(window,s.pid);
        if(system_indicator) { std::printf("{\"event\":\"single_private_system_indicator\",\"class\":\"%ls\",\"system_module_verified\":true}\n",name);return TRUE; }
        ++s.visible;if(std::wstring_view(name)==class_name)s.found=window;else {
            ++s.extra;RECT area{};GetWindowRect(window,&area);
            std::printf("{\"event\":\"single_extra_root\",\"class\":\"%ls\",\"style\":%llu,\"exstyle\":%llu,\"width\":%ld,\"height\":%ld,\"title_characters\":%d}\n",name,static_cast<unsigned long long>(GetWindowLongPtrW(window,GWL_STYLE)),static_cast<unsigned long long>(GetWindowLongPtrW(window,GWL_EXSTYLE)),area.right-area.left,area.bottom-area.top,GetWindowTextLengthW(window));
        }return TRUE;
    },reinterpret_cast<LPARAM>(&sample));visible=sample.visible;extra=sample.extra;return sample.found;
}
com_ptr<IUIAutomation> automation() { com_ptr<IUIAutomation> result;winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),result.put_void()));return result; }
com_ptr<IUIAutomationElement> element(IUIAutomation* client,HWND window) { com_ptr<IUIAutomationElement> result;winrt::check_hresult(client->ElementFromHandle(window,result.put()));return result; }
com_ptr<IUIAutomationTextPattern> pattern(IUIAutomationElement* item) { require(item!=nullptr,"Missing native UIA element.");com_ptr<IUIAutomationTextPattern> result;winrt::check_hresult(item->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),result.put_void()));require(result!=nullptr,"Element's own TextPattern is absent.");return result; }
bool paint_ink(HWND child) {
    RECT area{};GetClientRect(child,&area);const auto width=area.right,height=area.bottom;if(width<1 || height<1)return false;
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    const auto dc=CreateCompatibleDC(nullptr);void* pixels{};const auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);if(!dc || !bitmap) { if(bitmap)DeleteObject(bitmap);if(dc)DeleteDC(dc);return false; }
    const auto old=SelectObject(dc,bitmap);FillRect(dc,&area,GetSysColorBrush(COLOR_WINDOW));SendMessageW(child,WM_PRINT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_ERASEBKGND|PRF_CHILDREN);GdiFlush();
    const auto background=GetSysColor(COLOR_WINDOW);const unsigned expected=(GetRValue(background)<<16)|(GetGValue(background)<<8)|GetBValue(background);unsigned ink{};
    const auto values=static_cast<unsigned*>(pixels);for(int i=0;i<width*height;++i)ink+=(values[i]&0xFFFFFF)!=expected;
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);return ink>20;
}
bool covers(IUIAutomationTextRange* range,POINT point) {
    Array rectangles;winrt::check_hresult(range->GetBoundingRectangles(&rectangles.value));if(!rectangles.value)return false;LONG first{},last{};SafeArrayGetLBound(rectangles.value,1,&first);SafeArrayGetUBound(rectangles.value,1,&last);
    for(LONG i=first;i+3<=last;i+=4) { double r[4]{};for(LONG n=0;n<4;++n) { LONG at=i+n;SafeArrayGetElement(rectangles.value,&at,&r[n]); }if(point.x>=r[0] && point.x<r[0]+r[2] && point.y>=r[1] && point.y<r[1]+r[3])return true; }return false;
}
com_ptr<IUIAutomationTextRange> inspect(DWORD pid,bool mutate,const Options& config,const Document& expected) {
    const bool overlay=config.overlay,transparent=config.transparent;
    Handle own{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid)};wchar_t target[32768]{},self[32768]{};DWORD size=32768;
    require(own.value && QueryFullProcessImageNameW(own.value,0,target,&size) && GetModuleFileNameW(nullptr,self,32768) && _wcsicmp(target,self)==0,"Inspection is limited to this exact test executable.");
    unsigned visible{},extra{};HWND root{};
    // A top-level HWND exists before its native children, fonts and first
    // focus operation are ready. Wait for our explicit marker, not merely
    // Process.MainWindowHandle; never turn that startup race into a Close.
    for(int attempt=0;attempt<250;++attempt) { root=find(pid,visible,extra);if(root && GetPropW(root,L"OkuReadSingle.Ready"))break;root=nullptr;Sleep(20); }
    require(root && GetPropW(root,L"OkuReadSingle.Ready"),"Own reading test not ready.");require(visible==1 && extra==0,"Unexpected extra visible test window.");
    require((GetWindowLongPtrW(root,GWL_EXSTYLE)&(WS_EX_TRANSPARENT|WS_EX_NOACTIVATE))==0,"Reading overlay is click-through or non-activating.");
    if(overlay && !transparent) { BYTE alpha{};DWORD flags{};COLORREF key{};require(GetLayeredWindowAttributes(root,&key,&alpha,&flags) && alpha==255 && flags==LWA_ALPHA,"Unexpected overlay alpha/color-key policy."); }
    if(transparent) {
        require(GetPropW(root,L"OkuReadSingle.Transparent") && !GetPropW(root,L"OkuReadSingle.PresentFailures"),"Per-pixel transparent presentation failed.");
        require(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadSingle.ClearPixels"))>0 && reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadSingle.HitPixels"))>0 && reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadSingle.OpaqueTextPixels"))>20,"Transparent background, hittable words or opaque ink are missing.");
        RECT r{};GetWindowRect(root,&r);const POINT gap{r.left+std::max<LONG>(2,(r.right-r.left)/2),r.top+2};require(GetAncestor(WindowFromPoint(gap),GA_ROOT)!=root,"Transparent margin still owns point hits.");
    }
    auto client=automation();const auto edit=GetDlgItem(root,text_id);auto item=element(client.get(),edit);CONTROLTYPEID type{};winrt::check_hresult(item->get_CurrentControlType(&type));require(type==UIA_DocumentControlTypeId,"Native text is not a Document.");
    auto provider=pattern(item.get());com_ptr<IUIAutomationTextRange> document;winrt::check_hresult(provider->get_DocumentRange(document.put()));require(text(document.get())==normalized(expected.value),"UIA document differs from the complete expected text.");
    std::printf("{\"event\":\"single_reading_phase\",\"phase\":1}\n");std::fflush(stdout);
    SupportedTextSelection supported{};winrt::check_hresult(provider->get_SupportedTextSelection(&supported));require(supported==SupportedTextSelection_Single,"Native text selection capability missing.");
    const auto point_count=reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadSingle.PointCount"));require(point_count>0 && point_count<=128,"No bounded visible word points.");
    for(size_t i=0;i<point_count;++i) {
        const auto x=L"OkuReadSingle.PointX"+std::to_wstring(i),y=L"OkuReadSingle.PointY"+std::to_wstring(i);POINT point{static_cast<LONG>(reinterpret_cast<INT_PTR>(GetPropW(root,x.c_str()))),static_cast<LONG>(reinterpret_cast<INT_PTR>(GetPropW(root,y.c_str())))};
        const auto source=L"OkuReadSingle.WordIndex"+std::to_wstring(i);const auto word_index=reinterpret_cast<UINT_PTR>(GetPropW(root,source.c_str()));require(word_index<expected.words.size(),"Invalid visible source word index.");const auto& expected_word=expected.words[word_index].value;
        require(GetAncestor(WindowFromPoint(point),GA_ROOT)==root,"Native word point misses the one test window.");
        com_ptr<IUIAutomationElement> hit;winrt::check_hresult(client->ElementFromPoint(point,hit.put()));int hit_pid{};winrt::check_hresult(hit->get_CurrentProcessId(&hit_pid));require(static_cast<DWORD>(hit_pid)==pid,"Global UIA point hit another process.");
        CONTROLTYPEID hit_type{};hit->get_CurrentControlType(&hit_type);std::printf("{\"event\":\"single_word_point\",\"index\":%zu,\"x\":%ld,\"y\":%ld,\"uia_type\":%d}\n",i,point.x,point.y,hit_type);std::fflush(stdout);
        auto hit_pattern=pattern(hit.get());com_ptr<IUIAutomationTextRange> whole,word;winrt::check_hresult(hit_pattern->get_DocumentRange(whole.put()));require(text(whole.get())==normalized(expected.value),"Global hit's own TextPattern is wrong.");
        winrt::check_hresult(provider->RangeFromPoint(point,word.put()));require(word!=nullptr,"Point range is absent.");winrt::check_hresult(word->ExpandToEnclosingUnit(TextUnit_Word));const auto found=text(word.get());
        if(expected.words[word_index].ordinary)require(found==expected_word,"Point-to-word expansion is wrong.");else require(!found.empty(),"Unicode point has no readable text unit.");
        require(covers(word.get(),point),"Word bounds miss independently measured native word point.");
    }
    // HDCs are process-local. Ask the own fixture to render its native child
    // in that child's process; never pass a driver-owned HDC across processes.
    DWORD_PTR ink{};require(SendMessageTimeoutW(root,paint_message,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&ink) && ink==1,"Non-empty native text has no ink in generated memory rendering.");
    std::printf("{\"event\":\"single_reading_phase\",\"phase\":2}\n");std::fflush(stdout);
    if(mutate) {
        winrt::check_hresult(item->SetFocus());BOOL focused{};winrt::check_hresult(item->get_CurrentHasKeyboardFocus(&focused));require(focused!=FALSE,"Text element did not obtain keyboard focus.");
        com_ptr<IUIAutomationTextRange> first;winrt::check_hresult(document->Clone(first.put()));winrt::check_hresult(first->MoveEndpointByRange(TextPatternRangeEndpoint_End,first.get(),TextPatternRangeEndpoint_Start));winrt::check_hresult(first->ExpandToEnclosingUnit(TextUnit_Word));winrt::check_hresult(first->Select());
        com_ptr<IUIAutomationTextRangeArray> selections;winrt::check_hresult(provider->GetSelection(selections.put()));int count{};winrt::check_hresult(selections->get_Length(&count));require(count==1,"Selected range not returned.");com_ptr<IUIAutomationTextRange> round_trip;winrt::check_hresult(selections->GetElement(0,round_trip.put()));require(text(round_trip.get())==expected.words.front().value,"Selection reports success without changing state.");
        winrt::check_hresult(first->MoveEndpointByRange(TextPatternRangeEndpoint_End,first.get(),TextPatternRangeEndpoint_Start));winrt::check_hresult(first->Select());
        com_ptr<IUIAutomationTextPattern2> provider2;winrt::check_hresult(item->GetCurrentPatternAs(UIA_TextPattern2Id,__uuidof(IUIAutomationTextPattern2),provider2.put_void()));BOOL active{};com_ptr<IUIAutomationTextRange> caret;winrt::check_hresult(provider2->GetCaretRange(&active,caret.put()));require(active && caret && text(caret.get()).empty(),"Focused native document has no active degenerate caret range.");
        // Navigation spans the whole native document, including offscreen
        // lines. It must never stop at a viewport-sized page.
        if(config.content!=L"sentence" && std::all_of(expected.words.begin(),expected.words.end(),[](const auto& w) { return w.ordinary; })) {
            com_ptr<IUIAutomationTextRange> walk;winrt::check_hresult(document->Clone(walk.put()));winrt::check_hresult(walk->MoveEndpointByRange(TextPatternRangeEndpoint_End,walk.get(),TextPatternRangeEndpoint_Start));winrt::check_hresult(walk->ExpandToEnclosingUnit(TextUnit_Word));
            for(size_t i=0;i<expected.words.size();++i) {
                for(unsigned whitespace=0;text(walk.get()).empty() && whitespace<16;++whitespace) { int moved{};winrt::check_hresult(walk->Move(TextUnit_Word,1,&moved));require(moved==1,"Word navigation stopped in whitespace."); }
                if(text(walk.get())!=expected.words[i].value)std::printf("{\"event\":\"single_navigation_mismatch\",\"index\":%zu,\"expected_characters\":%zu,\"actual_characters\":%zu}\n",i,expected.words[i].value.size(),text(walk.get()).size());
                require(text(walk.get())==expected.words[i].value,"Full word navigation stopped or changed order.");
                if(i+1<expected.words.size()) { int moved{};winrt::check_hresult(walk->Move(TextUnit_Word,1,&moved));require(moved==1,"Word navigation ended before the document did."); }
            }
        }
        if(config.content!=L"sentence" || config.ocr_stdin) {
            const auto last=SysAllocString(expected.words.back().value.c_str());com_ptr<IUIAutomationTextRange> end;const auto found=document->FindText(last,TRUE,FALSE,end.put());SysFreeString(last);winrt::check_hresult(found);require(end && text(end.get())==expected.words.back().value,"Final word is absent from the native document.");
            winrt::check_hresult(end->Select());winrt::check_hresult(end->ScrollIntoView(FALSE));
            size_t end_points{};bool last_covered=false;
            for(unsigned attempt=0;attempt<30 && !last_covered;++attempt) {
            DWORD_PTR refreshed{};require(SendMessageTimeoutW(root,points_message,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&refreshed)!=FALSE,"Native scroll geometry refresh failed.");
            end_points=reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadSingle.PointCount"));
            for(size_t i=0;i<end_points;++i) {
                const auto key=L"OkuReadSingle.WordIndex"+std::to_wstring(i);if(reinterpret_cast<UINT_PTR>(GetPropW(root,key.c_str()))!=expected.words.size()-1)continue;
                const auto x=L"OkuReadSingle.PointX"+std::to_wstring(i),y=L"OkuReadSingle.PointY"+std::to_wstring(i);
                const POINT point{static_cast<LONG>(reinterpret_cast<INT_PTR>(GetPropW(root,x.c_str()))),static_cast<LONG>(reinterpret_cast<INT_PTR>(GetPropW(root,y.c_str())))};last_covered=covers(end.get(),point);
            }
            if(!last_covered)Sleep(10);
            }
            if(!last_covered)std::printf("{\"event\":\"single_scroll_mismatch\",\"last_y\":%lld,\"edit_height\":%lld,\"first_character\":%lld,\"first_line\":%lld,\"visible_points\":%zu}\n",static_cast<long long>(reinterpret_cast<INT_PTR>(GetPropW(root,L"OkuReadSingle.LastY"))),static_cast<long long>(reinterpret_cast<INT_PTR>(GetPropW(root,L"OkuReadSingle.EditHeight"))),static_cast<long long>(reinterpret_cast<INT_PTR>(GetPropW(root,L"OkuReadSingle.FirstCharacter"))),static_cast<long long>(reinterpret_cast<INT_PTR>(GetPropW(root,L"OkuReadSingle.FirstLine"))),static_cast<size_t>(end_points));
            require(last_covered,"Last word bounds miss its native glyph point after scrolling.");
            std::printf("{\"event\":\"single_document_extent\",\"characters\":%zu,\"words\":%zu,\"last_word_accessible\":true}\n",expected.value.size(),expected.words.size());
            if(config.content==L"long") {
                require(PostMessageW(edit,WM_VSCROLL,SB_TOP,0)!=FALSE,"Own native scroll-to-top was not queued.");bool at_top=false;
                for(unsigned attempt=0;attempt<30 && !at_top;++attempt) { Sleep(10);DWORD_PTR refreshed{};require(SendMessageTimeoutW(root,points_message,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&refreshed)!=FALSE,"Own browse geometry refresh failed.");at_top=!GetPropW(root,L"OkuReadSingle.FirstLine"); }
                require(at_top,"A fully offscreen selection pulled the browsing viewport back.");
            }
            winrt::check_hresult(first->Select());winrt::check_hresult(first->ScrollIntoView(TRUE));
        }
    }
    RECT surface{};GetWindowRect(root,&surface);
    std::printf("{\"event\":\"single_reading_contract\",\"passed\":true,\"visible_roots\":%u,\"extra_roots\":%u,\"word_points\":%zu,\"characters\":%zu,\"native_text\":true,\"selection_and_caret_tested\":%s,\"layered\":%s,\"transparent_background\":%s,\"surface_bytes\":%llu,\"last_present_us\":%llu,\"scanout_verified\":false,\"speech_verified\":false}\n",visible,extra,static_cast<size_t>(point_count),expected.value.size(),mutate?"true":"false",overlay?"true":"false",transparent?"true":"false",static_cast<unsigned long long>(surface.right-surface.left)*(surface.bottom-surface.top)*4,static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadSingle.PresentUs"))));return document;
}
int check(const Options& config) {
    require(okuread::prototype::on_isolated_test_desktop(),"Private check requires the verified non-input test desktop.");
    wchar_t self[32768]{};GetModuleFileNameW(nullptr,self,32768);
    for(int close_case=0;close_case<(config.content==L"sentence"?4:1);++close_case) {
        std::wstring command=L"\""+std::wstring(self)+L"\" --private-fixture "+(config.overlay?L"--overlay":L"--plain")+L" --points "+std::to_wstring(config.points);
        if(config.transparent)command+=L" --transparent";
        if(config.fake_root)command+=L" --fake-input-root";
        if(config.callback_fault)command+=L" --callback-fault";
        command+=L" --content "+config.content;
        STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION process{};require(CreateProcessW(self,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)!=FALSE,"Private test child launch failed.");Handle child{process.hProcess};CloseHandle(process.hThread);
        try {
            if(config.callback_fault) { require(WaitForSingleObject(child.value,3000)==WAIT_OBJECT_0,"Native callback failure did not exit.");DWORD code{};GetExitCodeProcess(child.value,&code);require(code==1,"Native callback failure was reported as success.");unsigned visible{},extra{};require(!find(process.dwProcessId,visible,extra) && visible==0,"A failed callback left native windows alive.");std::printf("{\"event\":\"single_callback_failure\",\"passed\":true}\n");return 0; }
            HWND root{};for(int attempt=0;attempt<200;++attempt) { unsigned visible{},extra{};root=find(process.dwProcessId,visible,extra);if(root && GetPropW(root,L"OkuReadSingle.Ready"))break;root=nullptr;if(WaitForSingleObject(child.value,20)==WAIT_OBJECT_0)break; }
            require(root!=nullptr,"Private single window did not become ready.");
            if(config.fake_root) { unsigned visible{},extra{};find(process.dwProcessId,visible,extra);require(extra==1 && visible==2,"A fake Windows input-helper class escaped extra-root detection.");PostMessageW(root,WM_CLOSE,0,0);require(WaitForSingleObject(child.value,3000)==WAIT_OBJECT_0,"Negative-control process did not close.");std::printf("{\"event\":\"single_input_helper_negative\",\"passed\":true}\n");return 0; }
            DWORD_PTR blank{};require(SendMessageTimeoutW(root,blank_control_message,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&blank) && blank==1,"Blank native text falsely passed the ink oracle.");auto retained=inspect(process.dwProcessId,true,config,generated(config.content,0,1));
            if(config.content!=L"sentence") {
                DWORD_PTR replaced{};require(SendMessageTimeoutW(root,replace_message,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&replaced) && replaced==1,"Native document reuse failed.");
                auto updated=inspect(process.dwProcessId,false,config,generated(config.content,0,1,1));require(updated!=nullptr,"Reused native document is absent.");
            }
            if(close_case==0) { auto client=automation();auto button=element(client.get(),GetDlgItem(root,close_id));com_ptr<IUIAutomationInvokePattern> invoke;winrt::check_hresult(button->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),invoke.put_void()));winrt::check_hresult(invoke->Invoke()); }
            else if(close_case==1)require(PostMessageW(root,WM_CLOSE,0,0)!=FALSE,"WM_CLOSE not queued.");
            else if(close_case==2)require(PostMessageW(root,WM_SYSCOMMAND,SC_CLOSE,0)!=FALSE,"SC_CLOSE not queued.");
            else require(PostMessageW(GetDlgItem(root,text_id),WM_KEYDOWN,VK_ESCAPE,0x00010001)!=FALSE,"Own focused Escape not queued.");
            require(WaitForSingleObject(child.value,3000)==WAIT_OBJECT_0,"One-window Close did not exit promptly.");DWORD code{};GetExitCodeProcess(child.value,&code);require(code==0,"One-window child exited abnormally.");
            Bstr stale;const auto retired=retained->GetText(-1,&stale.value);require(FAILED(retired) || !stale.value || SysStringLen(stale.value)==0,"Closed native range still exposes generated text.");
            unsigned visible{},extra{};require(!find(process.dwProcessId,visible,extra) && visible==0,"Own visible window survived process Close.");
            std::printf("{\"event\":\"single_reading_close\",\"case\":%d,\"passed\":true}\n",close_case);
        }catch(...) { TerminateProcess(child.value,90);WaitForSingleObject(child.value,3000);throw; }
    }
    return 0;
}
Document input_document() {
    const auto read_exact=[](void* destination,DWORD count) {
        auto cursor=static_cast<std::byte*>(destination);while(count) { DWORD got{};require(ReadFile(GetStdHandle(STD_INPUT_HANDLE),cursor,count,&got,nullptr) && got,"Truncated native reading input.");cursor+=got;count-=got; }
    };
    unsigned count{};read_exact(&count,sizeof(count));require(count>0 && count<=524288,"Native reading input exceeds its complete-document bound.");
    std::wstring value(count,L'\0');read_exact(value.data(),static_cast<DWORD>(count*sizeof(wchar_t)));
    for(size_t i=0;i<value.size();++i) {
        const auto ch=static_cast<unsigned>(value[i]);require(ch>=32 || ch==10 || ch==13 || ch==9,"Invalid control character in reading input.");
        if(ch>=0xd800 && ch<=0xdbff) { require(i+1<value.size() && value[i+1]>=0xdc00 && value[i+1]<=0xdfff,"Invalid native reading Unicode.");++i; }
        else require(ch<0xdc00 || ch>0xdfff,"Invalid native reading Unicode.");
    }
    auto result=okuread::reading_fixture::from_text(normalized(std::move(value)));require(!result.words.empty(),"No readable text was provided.");return result;
}
}
int wmain(int argc,wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    try {
        const auto config=options(argc,argv);
        if((config.check || config.fixture || config.private_inspect || config.inventory || config.fake_root || config.callback_fault) && !okuread::prototype::on_isolated_test_desktop())return 77;
        if(config.inventory) {
            Handle own{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,config.inspect)};wchar_t target[32768]{},self[32768]{};DWORD size=32768;
            require(own.value && QueryFullProcessImageNameW(own.value,0,target,&size) && GetModuleFileNameW(nullptr,self,32768) && _wcsicmp(target,self)==0,"Inventory is limited to this exact native test executable.");
            unsigned visible{},extra{};const auto root=find(config.inspect,visible,extra);require(root && visible==1 && !extra,"Unexpected root after native reading operations.");
            std::printf("{\"event\":\"single_private_inventory\",\"passed\":true,\"hwnd\":%llu,\"application_roots\":%u,\"extra_application_roots\":%u}\n",static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(root)),visible,extra);return 0;
        }
        auto data=config.ocr_stdin?input_document():generated(config.content,0,1);
        if(config.check || config.inspect) { winrt::init_apartment(winrt::apartment_type::multi_threaded);if(config.inspect) { auto retained=inspect(config.inspect,config.private_inspect,config,data);return retained?0:1; }return check(config); }
        const auto initialized=OleInitialize(nullptr);winrt::check_hresult(initialized);int result{};{ Window window(config,std::move(data));result=window.run(); }OleUninitialize();return result;
    }catch(const std::exception& error) { std::fprintf(stderr,"%s\n",error.what());return 1; }
    catch(const winrt::hresult_error& error) { std::fprintf(stderr,"Native/UIA failure 0x%08X\n",static_cast<unsigned>(error.code()));return 1; }
}
