#include "reading_view.hpp"
#include "protocol.hpp"
#include "text_readback.hpp"
#include <windows.h>
#include <richedit.h>
#include <commctrl.h>
#include <initguid.h>
#include <oleacc.h>
#include <winrt/base.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QScopedValueRollback>
#include <QStringView>
#include <vector>
#include <algorithm>
#include <stdexcept>
#include <utility>
#include <optional>

namespace okuread::prototype {
namespace {
constexpr wchar_t window_class[]=L"OkuReadPrototypeReading-v1";
constexpr unsigned text_id=1001,refresh_id=1002,review_id=1003,larger_id=1004,smaller_id=1005,close_id=1006;
constexpr unsigned document_message=WM_APP+75;
}
struct ReadingView::Impl {
    Actions actions;HWND window{},text{};HFONT font{};HMENU menu{};bool ole{},reviewed{},named{},shown{},fail_stream{};Measurement timing;
    winrt::com_ptr<IAccPropServices> properties;
    int points{12};QString family{QStringLiteral("Segoe UI")},content,title{QStringLiteral("OkuRead — reading view — no snapshot")};
    bool updating{},document_pending{};unsigned revision{},mutations{};
    std::optional<QString> pending_document;
    explicit Impl(Actions callbacks):actions(std::move(callbacks)) { }
    ~Impl() {
        // Native destruction and accessibility property removal may dispatch
        // messages. They must not call back into an already-tearing-down shell.
        actions={};++revision;pending_document.reset();
        if(properties && text) { const MSAAPROPID name=PROPID_ACC_NAME;properties->ClearHwndProps(text,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,&name,1); }
        if(window)DestroyWindow(window);
        properties=nullptr;if(font)DeleteObject(font);if(ole)OleUninitialize();
    }
    void failed() noexcept { ++timing.callback_failures;try { if(actions.failed)actions.failed(); }catch(...) { } }
    struct Mutation {
        Impl& self;explicit Mutation(Impl& value):self(value) { ++self.mutations; }
        ~Mutation() {
            if(--self.mutations==0)try { self.queue_document();if(self.actions.settled)self.actions.settled(); }catch(...) { self.failed(); }
        }
    };
    bool layout() const { RECT bounds{};return text && GetClientRect(window,&bounds) && bounds.right>0 && bounds.bottom>0 && MoveWindow(text,0,0,bounds.right,bounds.bottom,TRUE); }
    void colors() const {
        SendMessageW(text,EM_SETBKGNDCOLOR,0,GetSysColor(COLOR_WINDOW));
        CHARFORMAT2W format{};format.cbSize=sizeof(format);format.dwMask=CFM_COLOR;format.crTextColor=GetSysColor(COLOR_WINDOWTEXT);
        SendMessageW(text,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&format));
        SendMessageW(text,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&format));InvalidateRect(text,nullptr,TRUE);InvalidateRect(window,nullptr,TRUE);
    }
    bool stream(const QString& value) {
        QElapsedTimer timer;timer.start();timing.document_verified=false;timing.native_characters=0;const auto wide=value.toStdWString();
        struct Input { const BYTE* data;size_t bytes,position{};Impl* owner;unsigned revision; } input{reinterpret_cast<const BYTE*>(wide.data()),wide.size()*sizeof(wchar_t),0,this,revision};
        EDITSTREAM transfer{};transfer.dwCookie=reinterpret_cast<DWORD_PTR>(&input);
        transfer.pfnCallback=[](DWORD_PTR cookie,LPBYTE buffer,LONG requested,LONG* read)->DWORD {
            auto& source=*reinterpret_cast<Input*>(cookie);*read=0;
            if(source.revision!=source.owner->revision)return ERROR_CANCELLED;
            const auto count=std::min(static_cast<size_t>(requested),source.bytes-source.position);std::memcpy(buffer,source.data+source.position,count);source.position+=count;*read=static_cast<LONG>(count);return 0;
        };
        SendMessageW(text,EM_STREAMIN,SF_TEXT|SF_UNICODE,reinterpret_cast<LPARAM>(&transfer));timing.streaming_ms+=timer.nsecsElapsed()/1e6;
        if(transfer.dwError || input.position!=input.bytes || input.revision!=revision)return false;
        QElapsedTimer verification;verification.start();const auto okay=verify(wide,input.revision);timing.verification_ms=verification.nsecsElapsed()/1e6;
        if(!okay && input.revision==revision)++timing.verification_failures;return okay;
    }
    bool verify(std::wstring_view expected,unsigned version) {
        GETTEXTLENGTHEX length{GTL_NUMCHARS|GTL_PRECISE,1200};
        const auto count=SendMessageW(text,EM_GETTEXTLENGTHEX,reinterpret_cast<WPARAM>(&length),0);
        if(version!=revision || count<0 || static_cast<size_t>(count)>ipc::maximum_payload)return false;
        TextReadback<wchar_t> readback(expected);std::array<wchar_t,4097> chunk{};
        for(LONG at=0;at<count;) {
            const auto end=std::min<LONG>(static_cast<LONG>(count),at+4096);
            TEXTRANGEW range{{at,end},chunk.data()};
            const auto copied=SendMessageW(text,EM_GETTEXTRANGE,0,reinterpret_cast<LPARAM>(&range));
            if(version!=revision || copied!=end-at || !readback.consume(std::span<const wchar_t>(chunk.data(),static_cast<size_t>(copied))))return false;
            at=end;
        }
        timing.native_characters=static_cast<unsigned>(count);timing.document_verified=readback.complete();return timing.document_verified;
    }
    void metadata() {
        timing.display_characters=static_cast<unsigned>(content.size());
        const auto wide=title.toStdWString();SetWindowTextW(window,wide.c_str());
    }
    CHARRANGE source_selection() const { CHARRANGE selected{};SendMessageW(text,EM_EXGETSEL,0,reinterpret_cast<LPARAM>(&selected));return selected; }
    void restore_selection(CHARRANGE selected) const {
        const auto length=static_cast<LONG>(content.size());selected.cpMin=std::clamp<LONG>(selected.cpMin,0,length);selected.cpMax=std::clamp<LONG>(selected.cpMax,selected.cpMin,length);
        SendMessageW(text,EM_EXSETSEL,0,reinterpret_cast<LPARAM>(&selected));SendMessageW(text,EM_SCROLLCARET,0,0);
    }
    bool empty() {
        content.clear();timing.document_verified=false;timing.native_characters=0;
        const bool cleared=SetWindowTextW(text,L"")!=FALSE;SendMessageW(text,EM_EMPTYUNDOBUFFER,0,0);metadata();
        timing.document_verified=cleared && GetWindowTextLengthW(text)==0;return timing.document_verified;
    }
    bool drain_documents() {
        bool okay=true;
        // Publish the entire snapshot in one native document. Scrolling and
        // font reflow preserve that provider and its source character offsets.
        for(int attempts=0;pending_document && attempts<8;++attempts) {
            const auto version=revision;auto value=std::move(*pending_document);pending_document.reset();
            QScopedValueRollback guard(updating,true);timing.streaming_ms=0;timing.verification_ms=0;
            if(value.isEmpty()) { okay=empty();continue; }
            okay=stream(value);
            if(version!=revision)continue;
            if(!okay) { empty();continue; }
            QElapsedTimer formatting;formatting.start();content=std::move(value);SendMessageW(text,EM_EMPTYUNDOBUFFER,0,0);
            // Retain leading separators in the accessible document, but start
            // reading at the first nonblank character rather than a white view.
            int start{};while(start<content.size() && content[start].isSpace())++start;
            restore_selection({start,start});colors();metadata();
            const auto line=SendMessageW(text,EM_EXLINEFROMCHAR,0,start);
            SendMessageW(text,EM_LINESCROLL,0,line-SendMessageW(text,EM_GETFIRSTVISIBLELINE,0,0));timing.formatting_ms=formatting.nsecsElapsed()/1e6;
        }
        queue_document();return okay && !pending_document;
    }
    void queue_document() { if(pending_document && !document_pending)document_pending=PostMessageW(window,document_message,0,0)!=FALSE; }
    void geometry_changed() { if(actions.geometry_changed)actions.geometry_changed(); }
    void apply_font() {
        LOGFONTW logical{};logical.lfHeight=-MulDiv(points,static_cast<int>(GetDpiForWindow(window)),72);logical.lfCharSet=DEFAULT_CHARSET;
        const auto name=family.toStdWString();wcsncpy_s(logical.lfFaceName,name.c_str(),_TRUNCATE);
        const auto replacement=CreateFontIndirectW(&logical);if(!replacement)throw std::runtime_error("The Windows reading font could not be created.");
        SendMessageW(text,WM_SETFONT,reinterpret_cast<WPARAM>(replacement),TRUE);if(font)DeleteObject(font);font=replacement;
    }
    void fit() const {
        MONITORINFO monitor{sizeof(monitor)};if(!GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor))return;
        const auto dc=GetDC(text);if(!dc)return;const auto old=SelectObject(dc,font);TEXTMETRICW metrics{};GetTextMetricsW(dc,&metrics);SelectObject(dc,old);ReleaseDC(text,dc);
        // Size in text units and clamp to this monitor's actual work area.
        RECT size{0,0,std::max<LONG>(1,metrics.tmAveCharWidth)*80,std::max<LONG>(1,metrics.tmHeight+metrics.tmExternalLeading)*22};
        AdjustWindowRectExForDpi(&size,WS_OVERLAPPEDWINDOW,TRUE,WS_EX_TOPMOST,GetDpiForWindow(window));
        const auto width=std::min(size.right-size.left,monitor.rcWork.right-monitor.rcWork.left),height=std::min(size.bottom-size.top,monitor.rcWork.bottom-monitor.rcWork.top);
        SetWindowPos(window,HWND_TOPMOST,monitor.rcWork.left+(monitor.rcWork.right-monitor.rcWork.left-width)/2,monitor.rcWork.top+(monitor.rcWork.bottom-monitor.rcWork.top-height)/2,width,height,SWP_NOACTIVATE);
    }
    void close() { ShowWindow(window,SW_HIDE);if(actions.closed)actions.closed(); }
    bool key(WPARAM value) {
        if(value==VK_ESCAPE) { close();return true; }
        if(GetKeyState(VK_CONTROL)<0 && (value==VK_OEM_PLUS || value==VK_ADD || value==VK_OEM_MINUS || value==VK_SUBTRACT)) {
            if(actions.resize_font)actions.resize_font(value==VK_OEM_PLUS || value==VK_ADD?1:-1);return true;
        }
        return false;
    }
    static LRESULT CALLBACK text_procedure(HWND window,UINT message,WPARAM wparam,LPARAM lparam,UINT_PTR id,DWORD_PTR context) noexcept {
        auto& self=*reinterpret_cast<Impl*>(context);
        try { if(message==WM_KEYDOWN && self.key(wparam))return 0;
            if(message==WM_NCDESTROY)RemoveWindowSubclass(window,text_procedure,id);
            const auto result=DefSubclassProc(window,message,wparam,lparam);
            if(message==WM_PAINT)++self.timing.paint_events;
            return result;
        }catch(...) { self.failed();return 0; }
    }
    static LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM wparam,LPARAM lparam) noexcept {
        try { return dispatch(window,message,wparam,lparam); }
        catch(...) { if(auto* self=reinterpret_cast<Impl*>(GetWindowLongPtrW(window,GWLP_USERDATA)))self->failed();return 0; }
    }
    static LRESULT dispatch(HWND window,UINT message,WPARAM wparam,LPARAM lparam) {
        auto* self=reinterpret_cast<Impl*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE) { self=static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));self->window=window; }
        if(!self)return DefWindowProcW(window,message,wparam,lparam);
        switch(message) {
        case WM_SHOWWINDOW:
            // Numeric own-window diagnostics; no screen pixels or document
            // content. A test can distinguish an explicit hide from owner
            // visibility changes without inspecting any other application.
            SetPropW(window,L"OkuReadPrototype.ShowState",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(wparam)+1));
            SetPropW(window,L"OkuReadPrototype.ShowReason",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(lparam)+1));break;
        case WM_SIZE:if(self->text)self->layout();return 0;
        case WM_WINDOWPOSCHANGED:self->geometry_changed();break;
        case document_message:
            if(self->document_pending) { self->document_pending=false;if(!self->updating && !self->mutations) { Mutation mutation(*self);if(!self->drain_documents() && !self->pending_document)self->failed(); } }return 0;
        case WM_SETFOCUS:if(self->text)SetFocus(self->text);return 0;
        case WM_KEYDOWN:if(self->key(wparam))return 0;break;
        case WM_CLOSE:self->close();return 0;
        case WM_COMMAND:
            switch(LOWORD(wparam)) {
            case refresh_id:if(self->actions.refresh)self->actions.refresh();return 0;
            case review_id:self->reviewed=!self->reviewed;CheckMenuItem(self->menu,review_id,MF_BYCOMMAND|(self->reviewed?MF_CHECKED:MF_UNCHECKED));if(self->actions.review_changed)self->actions.review_changed();return 0;
            case larger_id:case smaller_id:if(self->actions.resize_font)self->actions.resize_font(LOWORD(wparam)==larger_id?1:-1);return 0;
            case close_id:case IDCANCEL:self->close();return 0;
            default:break;
            }break;
        case WM_DPICHANGED: {
            const auto* suggested=reinterpret_cast<const RECT*>(lparam);SetWindowPos(window,nullptr,suggested->left,suggested->top,suggested->right-suggested->left,suggested->bottom-suggested->top,SWP_NOACTIVATE|SWP_NOZORDER);
            try { const auto selected=self->source_selection();self->apply_font();self->layout();self->restore_selection(selected); }catch(...) { /* Keep the previous valid font. */ }return 0;
        }
        case WM_SYSCOLORCHANGE:case WM_SETTINGCHANGE:if(self->text)self->colors();break;
        case WM_NCDESTROY:SetWindowLongPtrW(window,GWLP_USERDATA,0);break;
        default:break;
        }
        return DefWindowProcW(window,message,wparam,lparam);
    }
};
ReadingView::ReadingView(Actions actions):impl_(std::make_unique<Impl>(std::move(actions))) {
    auto& p=*impl_;const auto initialized=OleInitialize(nullptr);if(FAILED(initialized))throw std::runtime_error("Windows reading accessibility could not initialize.");p.ole=true;
    // Keep the implementation loaded for process lifetime: an external AT
    // may retain a COM provider after the last document HWND is destroyed.
    static const auto library=LoadLibraryExW(L"msftedit.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);if(!library)throw std::runtime_error("The system Windows reading control is unavailable.");
    WNDCLASSEXW type{sizeof(type)};type.lpfnWndProc=Impl::procedure;type.hInstance=GetModuleHandleW(nullptr);type.hCursor=LoadCursorW(nullptr,IDC_ARROW);type.hbrBackground=GetSysColorBrush(COLOR_WINDOW);type.lpszClassName=window_class;
    if(!RegisterClassExW(&type) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)throw std::runtime_error("The reading window could not register.");
    p.menu=CreateMenu();const auto snapshot=CreatePopupMenu();if(!p.menu || !snapshot)throw std::runtime_error("The reading menu could not be created.");
    AppendMenuW(p.menu,MF_POPUP,reinterpret_cast<UINT_PTR>(snapshot),L"&Snapshot");
    AppendMenuW(snapshot,MF_STRING,refresh_id,L"&Refresh\tCtrl+Alt+G");AppendMenuW(snapshot,MF_STRING,review_id,L"Include &uncertain OCR (may be wrong)");
    AppendMenuW(snapshot,MF_SEPARATOR,0,nullptr);AppendMenuW(snapshot,MF_STRING,larger_id,L"Text &larger\tCtrl++");AppendMenuW(snapshot,MF_STRING,smaller_id,L"Text &smaller\tCtrl+-");
    AppendMenuW(snapshot,MF_SEPARATOR,0,nullptr);AppendMenuW(snapshot,MF_STRING,close_id,L"&Close overlay\tEsc");
    // The reading document is an independent top-level window, available in
    // Alt+Tab. Hiding/minimizing controls must not hide the retained document.
    // Shell Close/session revocation still explicitly clears and hides both.
    p.window=CreateWindowExW(WS_EX_TOPMOST|WS_EX_APPWINDOW,window_class,L"OkuRead — reading view — no snapshot",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,640,480,nullptr,p.menu,type.hInstance,&p);
    if(!p.window)throw std::runtime_error("The reading window could not be created.");
    p.text=CreateWindowExW(WS_EX_CLIENTEDGE,MSFTEDIT_CLASS,L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|WS_VSCROLL|ES_MULTILINE|ES_AUTOVSCROLL|ES_READONLY,0,0,1,1,p.window,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(text_id)),type.hInstance,nullptr);
    if(!p.text)throw std::runtime_error("The Windows reading document could not be created.");
    if(!SetWindowSubclass(p.text,Impl::text_procedure,1,reinterpret_cast<DWORD_PTR>(&p)))throw std::runtime_error("The reading keyboard commands could not initialize.");
    if(SendMessageW(p.text,EM_SETTEXTMODE,TM_PLAINTEXT,0)!=0)throw std::runtime_error("The reading document could not enter plain-text mode.");SendMessageW(p.text,EM_EXLIMITTEXT,0,ipc::maximum_payload);
    SendMessageW(p.text,EM_SETUNDOLIMIT,0,0);
    if(SUCCEEDED(CoCreateInstance(CLSID_AccPropServices,nullptr,CLSCTX_INPROC_SERVER,__uuidof(IAccPropServices),p.properties.put_void())))
        p.named=SUCCEEDED(p.properties->SetHwndPropStr(p.text,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,PROPID_ACC_NAME,L"Recognized snapshot text"));
    if(!SetPropW(p.window,L"OkuReadPrototype.Reading",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId()))))throw std::runtime_error("The reading window identity could not be established.");
    p.apply_font();p.colors();p.fit();if(!p.layout())throw std::runtime_error("The reading document could not be laid out.");p.metadata();
}
ReadingView::~ReadingView()=default;
bool ReadingView::set_document(const QString& value) noexcept {
    auto& p=*impl_;QElapsedTimer timer;timer.start();
    try {
    const auto requested=++p.revision;
    if(p.fail_stream) { p.fail_stream=false;throw std::runtime_error("Injected generated stream failure."); }
    p.pending_document=value;
    if(p.updating || p.mutations) {
        // A nested request invalidates the stream callback immediately. Its
        // replacement is coalesced until the outer native call unwinds; it
        // must not falsely report that a deferred document is committed.
        return false;
    }
    Impl::Mutation mutation(p);const bool okay=p.drain_documents();
    if(value.isEmpty()) { p.timing.streaming_ms=timer.nsecsElapsed()/1e6;p.timing.formatting_ms=0; }
    return okay && requested==p.revision;
    }catch(...) { p.pending_document.reset();try { p.empty(); }catch(...) { SetWindowTextW(p.text,L""); }return false; }
}
const QString& ReadingView::document() const { return impl_->content; }
bool ReadingView::mutation_active() const { return impl_->mutations || impl_->updating; }
bool ReadingView::set_title(const QString& value) noexcept { try { impl_->title=value;impl_->metadata();return true; }catch(...) { return false; } }
void ReadingView::set_review(bool enabled) { impl_->reviewed=enabled;CheckMenuItem(impl_->menu,review_id,MF_BYCOMMAND|(enabled?MF_CHECKED:MF_UNCHECKED)); }
bool ReadingView::review() const { return impl_->reviewed; }
bool ReadingView::set_font(int points,const QString& family) noexcept {
    auto& p=*impl_;if(p.updating || p.mutations)return false;
    try {
        Impl::Mutation mutation(p);const auto selected=p.source_selection();const auto version=p.revision;QElapsedTimer elapsed;elapsed.start();p.points=std::clamp(points,12,72);p.family=family;p.apply_font();if(!p.shown)p.fit();
        const bool okay=p.layout();p.timing.formatting_ms=elapsed.nsecsElapsed()/1e6;if(okay && version==p.revision)p.restore_selection(selected);if(p.pending_document)p.drain_documents();return okay && version==p.revision;
    }catch(...) { return false; }
}
bool ReadingView::show() {
    const auto version=impl_->revision;
    const auto current=[&] { return version==impl_->revision && !mutation_active() && impl_->timing.document_verified && !impl_->content.isEmpty(); };
    if(!current() || QStringView(impl_->content).trimmed().isEmpty() || !impl_->layout() || !contract() || !current()) { hide();return false; }
    QElapsedTimer timer;timer.start();impl_->shown=true;ShowWindow(impl_->window,SW_SHOWNORMAL);
    if(!current() || !IsWindowVisible(impl_->window)) { hide();return false; }
    SetWindowPos(impl_->window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
    if(!current()) { hide();return false; }
    SetForegroundWindow(impl_->window);if(!current()) { hide();return false; }
    SetFocus(impl_->text);if(!current()) { hide();return false; }
    UpdateWindow(impl_->window);if(!current()) { hide();return false; }
    UpdateWindow(impl_->text);impl_->timing.paint_ms=timer.nsecsElapsed()/1e6;
    if(!current() || !IsWindowVisible(impl_->text)) { hide();return false; }
    impl_->timing.foreground=GetForegroundWindow()==impl_->window;impl_->timing.child_focus=GetFocus()==impl_->text;return true;
}
void ReadingView::hide() noexcept { ShowWindow(impl_->window,SW_HIDE); }
ReadingView::Measurement ReadingView::measurement() const { return impl_->timing; }
void ReadingView::fixture_fail_next_stream() { impl_->fail_stream=true; }
std::uintptr_t ReadingView::handle() const { return reinterpret_cast<std::uintptr_t>(impl_->window); }
bool ReadingView::contract() const {
    const auto& p=*impl_;const auto style=GetWindowLongPtrW(p.text,GWL_STYLE);RECT parent{},child{};
    return p.named && IsWindow(p.window) && !GetWindow(p.window,GW_OWNER) && IsWindow(p.text) && (style&(ES_READONLY|ES_MULTILINE|WS_TABSTOP))==(ES_READONLY|ES_MULTILINE|WS_TABSTOP) &&
        (GetWindowLongPtrW(p.window,GWL_EXSTYLE)&WS_EX_TOPMOST) && GetClientRect(p.window,&parent) && GetWindowRect(p.text,&child) && parent.right>0 && parent.bottom>0 && child.right-child.left==parent.right && child.bottom-child.top==parent.bottom;
}
}
