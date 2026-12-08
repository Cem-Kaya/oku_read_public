// Background GUI driver. Runs only inside the private desktop created by
// oku_read_desktop_host. It launches the normal oku_read.exe in its isolated
// test mode, drives it with cross-process UI Automation and native window
// commands, and inspects only its own test processes' windows.
//
// What it proves: native command routing, lifecycle, own-window inventory,
// UIA text exposure and PrintWindow-rendered content on a private desktop.
// It does not prove physical visible painting on the owner's monitor, speech,
// Magnifier behavior or physical keyboard/mouse input.
#include "isolated_desktop.hpp"
#include <windows.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <tlhelp32.h>
#include <winrt/base.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {
using okuread::prototype::on_isolated_test_desktop;
using okuread::prototype::thread_desktop_name;
constexpr wchar_t controls_title[]=L"OkuRead — snapshot controls";
constexpr wchar_t options_title[]=L"OkuRead — options";
constexpr wchar_t reading_class[]=L"OkuReadPrototypeReading-v1";
// Independent oracle: generated protocol fixture -> reading_text(), full document, normalized trailing paragraph separators.
constexpr wchar_t expected_document[]=L"Monitor 1\nGenerated\n12345\nDialogue";
unsigned failures{};

std::string json(const std::wstring& value) {
    std::string result;
    for(const auto c:value) {
        if(c==L'"' || c==L'\\') { result+='\\';result+=static_cast<char>(c); }
        else if(c>=32 && c<127)result+=static_cast<char>(c);
        else { char code[8];std::snprintf(code,sizeof(code),"\\u%04x",static_cast<unsigned>(c));result+=code; }
    }
    return result;
}
long long now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void emit(const std::string& line) { std::printf("%s\n",line.c_str());std::fflush(stdout); }
void result(const std::string& step,bool passed,const std::string& details) {
    failures+=!passed;emit("{\"event\":\"check\",\"step\":\""+step+"\",\"passed\":"+(passed?"true":"false")+(details.empty()?"":","+details)+"}");
}
bool wait_until(const std::function<bool()>& ready,int timeout_ms) {
    const auto deadline=now_ms()+timeout_ms;
    while(now_ms()<deadline) { if(ready())return true;Sleep(25); }
    return ready();
}

struct Win { HWND handle{};std::wstring cls,title,module;RECT bounds{};bool visible{};LONG_PTR style{},ex_style{};HWND owner{};bool overlay{}; };
std::vector<Win> windows_of(DWORD pid) {
    std::map<std::uintptr_t,std::wstring> modules;
    const auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,pid);MODULEENTRY32W item{sizeof(item)};
    if(snapshot!=INVALID_HANDLE_VALUE) { for(BOOL more=Module32FirstW(snapshot,&item);more;more=Module32NextW(snapshot,&item))modules.emplace(reinterpret_cast<std::uintptr_t>(item.modBaseAddr),item.szExePath);CloseHandle(snapshot); }
    struct Context { DWORD pid;const std::map<std::uintptr_t,std::wstring>& modules;std::vector<Win> found; } context{pid,modules,{}};
    EnumWindows([](HWND window,LPARAM data)->BOOL {
        auto& c=*reinterpret_cast<Context*>(data);DWORD owner{};GetWindowThreadProcessId(window,&owner);if(owner!=c.pid)return TRUE;
        Win w;w.handle=window;wchar_t name[256]{};GetClassNameW(window,name,256);w.cls=name;
        wchar_t title[512]{};GetWindowTextW(window,title,512);w.title=title;GetWindowRect(window,&w.bounds);w.visible=IsWindowVisible(window)!=FALSE;
        w.style=GetWindowLongPtrW(window,GWL_STYLE);w.ex_style=GetWindowLongPtrW(window,GWL_EXSTYLE);w.owner=GetWindow(window,GW_OWNER);
        const auto module=static_cast<std::uintptr_t>(GetClassLongPtrW(window,GCLP_HMODULE));
        if(const auto found=c.modules.find(module);found!=c.modules.end())w.module=found->second;
        w.overlay=reinterpret_cast<std::uintptr_t>(GetPropW(window,L"OkuReadPrototype.SpatialOverlay"))==c.pid;c.found.push_back(std::move(w));return TRUE;
    },reinterpret_cast<LPARAM>(&context));
    return context.found;
}
enum class Role { controls,options,reading,overlay,system_input_helper,other };
Role role(const Win& w) {
    if(w.cls==reading_class)return Role::reading;if(w.overlay)return Role::overlay;
    if(w.title==controls_title)return Role::controls;if(w.title==options_title)return Role::options;
    wchar_t system[MAX_PATH]{};const auto length=GetSystemDirectoryW(system,MAX_PATH);const auto module=std::wstring(system,length)+L"\\InputSwitch.dll";
    if(((w.title.empty() && (w.cls==L"UAC_InputIndicatorOverlayWnd" || w.cls==L"UAC Input Indicator")) || (w.cls==L"Shell_InputSwitchTopLevelWindow" && w.title==L"Input Flyout")) && _wcsicmp(w.module.c_str(),module.c_str())==0)return Role::system_input_helper;
    return Role::other;
}
const char* role_name(Role r) { switch(r) { case Role::controls:return "controls";case Role::options:return "options";case Role::reading:return "reading";case Role::overlay:return "overlay";case Role::system_input_helper:return "system_input_helper";default:return "other"; } }
HWND find(DWORD pid,Role wanted,bool visible_only=false) { for(const auto& w:windows_of(pid))if(role(w)==wanted && (!visible_only || w.visible))return w.handle;return nullptr; }
std::string inventory(DWORD pid,unsigned* unexpected=nullptr,std::map<Role,unsigned>* counts=nullptr) {
    std::string items;unsigned other{};
    for(const auto& w:windows_of(pid)) {
        if(!w.visible)continue;const auto r=role(w);if(counts)++(*counts)[r];other+=r==Role::other;
        if(!items.empty())items+=',';
        items+="{\"role\":\""+std::string(role_name(r))+"\",\"class\":\""+json(w.cls)+"\",\"title\":\""+json(w.title)+"\",\"module\":\""+json(w.module)+"\",\"left\":"+std::to_string(w.bounds.left)+",\"top\":"+std::to_string(w.bounds.top)+
            ",\"width\":"+std::to_string(w.bounds.right-w.bounds.left)+",\"height\":"+std::to_string(w.bounds.bottom-w.bounds.top)+",\"style\":"+std::to_string(w.style)+",\"ex_style\":"+std::to_string(w.ex_style)+",\"owned\":"+(w.owner?"true":"false")+"}";
    }
    if(unexpected)*unexpected=other;return "\"visible_windows\":["+items+"]";
}
// Every own top-level must answer WM_NULL; a hung GUI thread fails here.
bool responsive(DWORD pid,long long& worst_ms) {
    worst_ms=0;bool okay=true;
    for(const auto& w:windows_of(pid)) {
        if(!w.visible && role(w)!=Role::controls)continue;
        const auto started=now_ms();DWORD_PTR ignored{};const bool answered=SendMessageTimeoutW(w.handle,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,3000,&ignored)!=0;
        worst_ms=std::max(worst_ms,now_ms()-started);okay=okay && answered;
    }
    return okay;
}

// PrintWindow renders our own window into memory; nothing is saved.
struct Ink { bool printed{};unsigned ink{},pixels{}; };
Ink ink(HWND window,RECT region,UINT flags) {
    Ink measured;RECT outer{};if(!GetWindowRect(window,&outer))return measured;const int width=outer.right-outer.left,height=outer.bottom-outer.top;if(width<=0 || height<=0)return measured;
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(info.bmiHeader);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* bits{};const auto dc=CreateCompatibleDC(nullptr);const auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
    if(!dc || !bitmap) { if(bitmap)DeleteObject(bitmap);if(dc)DeleteDC(dc);return measured; }
    const auto old=SelectObject(dc,bitmap);std::fill_n(static_cast<DWORD*>(bits),static_cast<size_t>(width)*height,0x00ff00ffU);
    measured.printed=PrintWindow(window,dc,flags)!=FALSE;GdiFlush();
    const auto* pixels=static_cast<const DWORD*>(bits);
    region.left=std::clamp<LONG>(region.left,0,width);region.right=std::clamp<LONG>(region.right,0,width);region.top=std::clamp<LONG>(region.top,0,height);region.bottom=std::clamp<LONG>(region.bottom,0,height);
    // Ink: pixels far from the region's most common colour. The magenta fill
    // marks pixels PrintWindow never wrote; those are reported, not counted.
    std::map<DWORD,unsigned> histogram;for(LONG y=region.top;y<region.bottom;++y)for(LONG x=region.left;x<region.right;++x)++histogram[pixels[y*width+x]&0xffffff];
    DWORD background{};unsigned most{};for(const auto& [colour,count]:histogram)if(count>most) { most=count;background=colour; }
    const auto distance=[](DWORD a,DWORD b) { return std::abs(int(a&255)-int(b&255))+std::abs(int((a>>8)&255)-int((b>>8)&255))+std::abs(int((a>>16)&255)-int((b>>16)&255)); };
    for(LONG y=region.top;y<region.bottom;++y)for(LONG x=region.left;x<region.right;++x) { const auto p=pixels[y*width+x]&0xffffff;++measured.pixels;measured.ink+=p!=0xff00ff && distance(p,background)>192; }
    if(background==0xff00ff)measured.ink=0;
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);return measured;
}
RECT to_window(HWND window,RECT screen) { RECT outer{};GetWindowRect(window,&outer);OffsetRect(&screen,-outer.left,-outer.top);return screen; }
RECT client_in_window(HWND window,HWND client) { RECT r{};GetClientRect(client,&r);MapWindowPoints(client,nullptr,reinterpret_cast<POINT*>(&r),2);return to_window(window,r); }
std::string ink_json(const char* name,const Ink& value) { return std::string("\"")+name+"\":{\"printed\":"+(value.printed?"true":"false")+",\"ink\":"+std::to_string(value.ink)+",\"pixels\":"+std::to_string(value.pixels)+"}"; }

// Positive/negative controls for the PrintWindow method itself.
LRESULT CALLBACK control_procedure(HWND window,UINT message,WPARAM wparam,LPARAM lparam) {
    if(message==WM_PAINT) {
        PAINTSTRUCT paint{};const auto dc=BeginPaint(window,&paint);RECT r{};GetClientRect(window,&r);FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        if(GetPropW(window,L"OkuReadDriver.Ink")) { SetTextColor(dc,RGB(0,0,0));SetBkMode(dc,TRANSPARENT);DrawTextW(dc,L"Generated control 12345 Generated control 12345",-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE); }
        EndPaint(window,&paint);return 0;
    }
    return DefWindowProcW(window,message,wparam,lparam);
}
bool paint_method_controls() {
    WNDCLASSW type{};type.lpfnWndProc=control_procedure;type.hInstance=GetModuleHandleW(nullptr);type.lpszClassName=L"OkuReadDriverPaintControl";RegisterClassW(&type);
    const auto make=[&](bool painted) { const auto w=CreateWindowExW(WS_EX_TOOLWINDOW,type.lpszClassName,L"",WS_POPUP|WS_VISIBLE,40,40,420,80,nullptr,nullptr,type.hInstance,nullptr);if(w && painted)SetPropW(w,L"OkuReadDriver.Ink",reinterpret_cast<HANDLE>(1));if(w) { InvalidateRect(w,nullptr,TRUE);UpdateWindow(w); }return w; };
    const auto positive=make(true),negative=make(false);RECT region{0,0,420,80};
    const auto full_positive=ink(positive,region,PW_RENDERFULLCONTENT),full_negative=ink(negative,region,PW_RENDERFULLCONTENT),plain_positive=ink(positive,region,0),plain_negative=ink(negative,region,0);
    DestroyWindow(positive);DestroyWindow(negative);
    const bool usable=plain_positive.printed && plain_positive.ink>50 && plain_negative.printed && plain_negative.ink==0;
    result("paint_method_controls",usable,ink_json("full_positive",full_positive)+","+ink_json("full_negative",full_negative)+","+ink_json("plain_positive",plain_positive)+","+ink_json("plain_negative",plain_negative));
    return usable;
}

struct Uia {
    winrt::com_ptr<IUIAutomation> automation;
    winrt::com_ptr<IUIAutomationElement> element(HWND window) { winrt::com_ptr<IUIAutomationElement> e;if(FAILED(automation->ElementFromHandle(window,e.put())))return nullptr;return e; }
    winrt::com_ptr<IUIAutomationElement> first(IUIAutomationElement* root,PROPERTYID property,const wchar_t* value,CONTROLTYPEID type) {
        if(!root)return nullptr;VARIANT text{};text.vt=VT_BSTR;text.bstrVal=SysAllocString(value);VARIANT kind{};kind.vt=VT_I4;kind.lVal=type;
        winrt::com_ptr<IUIAutomationCondition> a,b,both;winrt::com_ptr<IUIAutomationElement> found;
        if(SUCCEEDED(automation->CreatePropertyCondition(property,text,a.put())) && SUCCEEDED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId,kind,b.put())) &&
            SUCCEEDED(automation->CreateAndCondition(a.get(),b.get(),both.put())))root->FindFirst(TreeScope_Descendants,both.get(),found.put());
        VariantClear(&text);return found;
    }
    bool invoke(IUIAutomationElement* e) {
        if(!e)return false;winrt::com_ptr<IUIAutomationInvokePattern> pattern;
        return SUCCEEDED(e->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),pattern.put_void())) && pattern && SUCCEEDED(pattern->Invoke());
    }
    bool invoke_button(HWND top,const wchar_t* name) { const auto root=element(top);return invoke(first(root.get(),UIA_NamePropertyId,name,UIA_ButtonControlTypeId).get()); }
    bool escape_focused(HWND top,const wchar_t* button) {
        const auto root=element(top);const auto target=first(root.get(),UIA_NamePropertyId,button,UIA_ButtonControlTypeId);
        const bool requested=target && SUCCEEDED(target->SetFocus());const auto thread=GetWindowThreadProcessId(top,nullptr);GUITHREADINFO info{sizeof(info)};
        const bool focused=requested && GetGUIThreadInfo(thread,&info) && info.hwndFocus && (info.hwndFocus==top || IsChild(top,info.hwndFocus));
        BOOL has_focus{};const bool uia_focused=target && SUCCEEDED(target->get_CurrentHasKeyboardFocus(&has_focus)) && has_focus;
        // Query only this application's target. Global GetFocusedElement can
        // refer to the input desktop, not this deliberately inactive desktop.
        result("private_focus_before_escape",focused && uia_focused,"\"focus_requested\":"+std::string(requested?"true":"false")+",\"native_focus\":"+(focused?"true":"false")+",\"uia_target_has_focus\":"+(uia_focused?"true":"false")+",\"native_active_matches\":"+(info.hwndActive==top?"true":"false"));
        return focused && uia_focused && PostMessageW(info.hwndFocus,WM_KEYDOWN,VK_ESCAPE,0x00010001)!=FALSE && PostMessageW(info.hwndFocus,WM_KEYUP,VK_ESCAPE,0xc0010001)!=FALSE;
    }
    bool toggle(HWND top) {
        const auto root=element(top);const auto box=first(root.get(),UIA_NamePropertyId,L"Read replacement words on the desktop with a screen reader",UIA_CheckBoxControlTypeId);winrt::com_ptr<IUIAutomationTogglePattern> pattern;
        return box && SUCCEEDED(box->GetCurrentPatternAs(UIA_TogglePatternId,__uuidof(IUIAutomationTogglePattern),pattern.put_void())) && pattern && SUCCEEDED(pattern->Toggle());
    }
    bool font(HWND options,int points) {
        const auto root=element(options);const auto spinner=first(root.get(),UIA_NamePropertyId,L"Interface and reading text size",UIA_SpinnerControlTypeId);winrt::com_ptr<IUIAutomationRangeValuePattern> range;
        return spinner && SUCCEEDED(spinner->GetCurrentPatternAs(UIA_RangeValuePatternId,__uuidof(IUIAutomationRangeValuePattern),range.put_void())) && range && SUCCEEDED(range->SetValue(points));
    }
    bool button_inside(HWND top,const wchar_t* name) {
        const auto root=element(top);const auto button=first(root.get(),UIA_NamePropertyId,name,UIA_ButtonControlTypeId);RECT box{},client{};
        if(!button || FAILED(button->get_CurrentBoundingRectangle(&box)) || !GetClientRect(top,&client))return false;
        MapWindowPoints(top,nullptr,reinterpret_cast<POINT*>(&client),2);emit("{\"event\":\"command_geometry\",\"name\":\""+json(name)+"\",\"left\":"+std::to_string(box.left)+",\"top\":"+std::to_string(box.top)+",\"right\":"+std::to_string(box.right)+",\"bottom\":"+std::to_string(box.bottom)+",\"client_left\":"+std::to_string(client.left)+",\"client_top\":"+std::to_string(client.top)+",\"client_right\":"+std::to_string(client.right)+",\"client_bottom\":"+std::to_string(client.bottom)+"}");return box.right>box.left && box.bottom>box.top && box.left>=client.left-1 && box.top>=client.top-1 && box.right<=client.right+1 && box.bottom<=client.bottom+1;
    }
    bool close_window(HWND top) { const auto root=element(top);winrt::com_ptr<IUIAutomationWindowPattern> window;return root && SUCCEEDED(root->GetCurrentPatternAs(UIA_WindowPatternId,__uuidof(IUIAutomationWindowPattern),window.put_void())) && window && SUCCEEDED(window->Close()); }
    // The system title bar Close button: the same command path as a click on X.
    // Identified by WM_GETTITLEBARINFOEX's close-button rectangle, not by a
    // localized name, then invoked through UIA like an assistive technology.
    bool titlebar_close(HWND top,std::string* detail=nullptr) {
        TITLEBARINFOEX bar{};bar.cbSize=sizeof(bar);SendMessageW(top,WM_GETTITLEBARINFOEX,0,reinterpret_cast<LPARAM>(&bar));const RECT close=bar.rgrect[5];
        const auto root=element(top);if(!root || IsRectEmpty(&close)) { if(detail)*detail="\"titlebar_close_rect\":false";return false; }
        winrt::com_ptr<IUIAutomationTreeWalker> walker;automation->get_RawViewWalker(walker.put());unsigned buttons{};winrt::com_ptr<IUIAutomationElement> chosen;
        const auto visit=[&](auto&& self,IUIAutomationElement* item,int depth)->void {
            if(!item || depth>3 || chosen)return;CONTROLTYPEID type{};item->get_CurrentControlType(&type);
            if(type==UIA_ButtonControlTypeId) { ++buttons;RECT r{};item->get_CurrentBoundingRectangle(&r);const POINT centre{(r.left+r.right)/2,(r.top+r.bottom)/2};if(PtInRect(&close,centre)) { chosen.copy_from(item);return; } }
            winrt::com_ptr<IUIAutomationElement> child;walker->GetFirstChildElement(item,child.put());
            while(child && !chosen) { self(self,child.get(),depth+1);winrt::com_ptr<IUIAutomationElement> next;walker->GetNextSiblingElement(child.get(),next.put());child=next; }
        };visit(visit,root.get(),0);
        const bool invoked=invoke(chosen.get());if(detail)*detail="\"titlebar_buttons_seen\":"+std::to_string(buttons)+",\"close_button_found\":"+(chosen?"true":"false")+",\"invoked\":"+(invoked?"true":"false");
        return invoked;
    }
    void dump(HWND top,const char* label) {
        const auto root=element(top);winrt::com_ptr<IUIAutomationTreeWalker> walker;automation->get_RawViewWalker(walker.put());
        const auto visit=[&](auto&& self,IUIAutomationElement* item,int depth)->void {
            if(!item || depth>4)return;CONTROLTYPEID type{};item->get_CurrentControlType(&type);BSTR name{},id{};item->get_CurrentName(&name);item->get_CurrentAutomationId(&id);RECT r{};item->get_CurrentBoundingRectangle(&r);
            winrt::com_ptr<IUnknown> pattern;item->GetCurrentPattern(UIA_InvokePatternId,pattern.put());
            emit(std::string("{\"event\":\"uia_node\",\"window\":\"")+label+"\",\"depth\":"+std::to_string(depth)+",\"type\":"+std::to_string(type)+",\"name\":\""+json(name?std::wstring(name,SysStringLen(name)):L"")+"\",\"id\":\""+json(id?std::wstring(id,SysStringLen(id)):L"")+"\",\"invoke\":"+(pattern?"true":"false")+",\"left\":"+std::to_string(r.left)+",\"top\":"+std::to_string(r.top)+",\"right\":"+std::to_string(r.right)+",\"bottom\":"+std::to_string(r.bottom)+"}");
            SysFreeString(name);SysFreeString(id);
            winrt::com_ptr<IUIAutomationElement> child;walker->GetFirstChildElement(item,child.put());
            while(child) { self(self,child.get(),depth+1);winrt::com_ptr<IUIAutomationElement> next;walker->GetNextSiblingElement(child.get(),next.put());child=next; }
        };visit(visit,root.get(),0);
    }
    std::wstring status(HWND controls) {
        const auto root=element(controls);if(!root)return {};VARIANT kind{};kind.vt=VT_I4;kind.lVal=UIA_TextControlTypeId;winrt::com_ptr<IUIAutomationCondition> condition;winrt::com_ptr<IUIAutomationElementArray> all;
        if(FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId,kind,condition.put())) || FAILED(root->FindAll(TreeScope_Descendants,condition.get(),all.put())) || !all)return {};
        int count{};all->get_Length(&count);std::wstring found;
        for(int i=0;i<count;++i) { winrt::com_ptr<IUIAutomationElement> e;all->GetElement(i,e.put());BSTR name{};if(e && SUCCEEDED(e->get_CurrentName(&name)) && name) { std::wstring n(name,SysStringLen(name));if(n.starts_with(L"Snapshot ready.") || n.starts_with(L"Overlay closed") || n.starts_with(L"The "))found=n;SysFreeString(name); } }
        return found;
    }
};
std::wstring normalized(std::wstring value) {
    std::wstring out;for(size_t i=0;i<value.size();++i) { if(value[i]==L'\r') { if(i+1<value.size() && value[i+1]==L'\n')++i;out+=L'\n'; }else out+=value[i]; }
    while(!out.empty() && out.back()==L'\n')out.pop_back();return out;
}
struct DocumentRead { bool text_ok{},value_ok{},legacy_ok{};int type{};std::wstring text,value,legacy; };
DocumentRead read_document(Uia& uia,HWND reading) {
    DocumentRead r;const auto child=GetDlgItem(reading,1001);const auto e=uia.element(child);if(!e)return r;e->get_CurrentControlType(&r.type);
    winrt::com_ptr<IUIAutomationTextPattern> text;winrt::com_ptr<IUIAutomationTextRange> range;BSTR value{};
    if(SUCCEEDED(e->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),text.put_void())) && text && SUCCEEDED(text->get_DocumentRange(range.put())) && range && SUCCEEDED(range->GetText(-1,&value))) {
        r.text_ok=true;r.text=normalized(std::wstring(value?value:L"",value?SysStringLen(value):0));SysFreeString(value);value=nullptr; }
    winrt::com_ptr<IUIAutomationValuePattern> plain;
    if(SUCCEEDED(e->GetCurrentPatternAs(UIA_ValuePatternId,__uuidof(IUIAutomationValuePattern),plain.put_void())) && plain && SUCCEEDED(plain->get_CurrentValue(&value))) {
        r.value_ok=true;r.value=normalized(std::wstring(value?value:L"",value?SysStringLen(value):0));SysFreeString(value);value=nullptr; }
    winrt::com_ptr<IUIAutomationLegacyIAccessiblePattern> legacy;
    if(SUCCEEDED(e->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,__uuidof(IUIAutomationLegacyIAccessiblePattern),legacy.put_void())) && legacy && SUCCEEDED(legacy->get_CurrentValue(&value))) {
        r.legacy_ok=true;r.legacy=normalized(std::wstring(value?value:L"",value?SysStringLen(value):0));SysFreeString(value); }
    return r;
}
size_t mismatch(const std::wstring& a,const std::wstring& b) { size_t i=0;while(i<a.size() && i<b.size() && a[i]==b[i])++i;return i==a.size() && i==b.size()?std::wstring::npos:i; }

// A screen-reader-like client: synchronous cross-process queries on every
// focus change and window/selection event, as assistive technology does.
struct AtLoad:winrt::implements<AtLoad,IUIAutomationEventHandler,IUIAutomationPropertyChangedEventHandler> {
    DWORD pid{};std::atomic<unsigned> events{},queries{},errors{};
    void query(IUIAutomationElement* sender) {
        if(!sender)return;int source{};if(FAILED(sender->get_CurrentProcessId(&source)) || static_cast<DWORD>(source)!=pid)return;
        ++events;BSTR name{};if(FAILED(sender->get_CurrentName(&name)))++errors;SysFreeString(name);
        winrt::com_ptr<IUIAutomationTextPattern> text;winrt::com_ptr<IUIAutomationTextRange> range;BSTR value{};
        if(SUCCEEDED(sender->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),text.put_void())) && text) {
            if(SUCCEEDED(text->get_DocumentRange(range.put())) && range && SUCCEEDED(range->GetText(4096,&value)))++queries;else ++errors;SysFreeString(value);
        }
    }
    HRESULT __stdcall HandleAutomationEvent(IUIAutomationElement* sender,EVENTID) noexcept override { try { query(sender); }catch(...) { ++errors; }return S_OK; }
    HRESULT __stdcall HandlePropertyChangedEvent(IUIAutomationElement* sender,PROPERTYID,VARIANT) noexcept override { try { query(sender); }catch(...) { ++errors; }return S_OK; }
};

struct App {
    std::wstring path;PROCESS_INFORMATION process{};
    bool start(DWORD& exit_code,bool wait_exit=false) {
        STARTUPINFOW startup{sizeof(startup)};std::wstring command=L"\""+path+L"\" --isolated-desktop-test --allow-screenshots";PROCESS_INFORMATION info{};
        if(!CreateProcessW(path.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&info))return false;CloseHandle(info.hThread);
        if(wait_exit) { const bool done=WaitForSingleObject(info.hProcess,10000)==WAIT_OBJECT_0;GetExitCodeProcess(info.hProcess,&exit_code);CloseHandle(info.hProcess);return done; }
        process=info;return true;
    }
    bool alive() const { return process.hProcess && WaitForSingleObject(process.hProcess,0)==WAIT_TIMEOUT; }
    void stop() { if(process.hProcess) { if(alive()) { TerminateProcess(process.hProcess,9);WaitForSingleObject(process.hProcess,5000); }CloseHandle(process.hProcess);process={}; } }
};
std::vector<DWORD> children_of(DWORD parent) {
    std::vector<DWORD> result;const auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);if(snapshot==INVALID_HANDLE_VALUE)return result;
    PROCESSENTRY32W entry{sizeof(entry)};for(BOOL more=Process32FirstW(snapshot,&entry);more;more=Process32NextW(snapshot,&entry))if(entry.th32ParentProcessID==parent)result.push_back(entry.th32ProcessID);
    CloseHandle(snapshot);return result;
}

struct Driver {
    Uia uia;App app;bool paint_usable{};unsigned cycle{};
    DWORD pid() const { return app.process.dwProcessId; }
    bool ensure_running() {
        if(app.alive())return true;app.stop();DWORD ignored{};if(!app.start(ignored))return false;
        const bool shown=wait_until([&] { return find(pid(),Role::controls,true)!=nullptr; },15000);
        result("launch",shown,"\"pid\":"+std::to_string(pid())+","+inventory(pid()));return shown;
    }
    // Reopen through the application's documented path: a second launch wakes it.
    bool reopen() {
        if(find(pid(),Role::controls,true))return true;DWORD code=1;const bool exited=app.start(code,true);
        const bool shown=wait_until([&] { return find(pid(),Role::controls,true)!=nullptr; },5000);long long worst{};const bool answering=responsive(pid(),worst);
        result("reopen_second_launch",exited && code==0 && shown && answering,"\"second_exit\":"+std::to_string(code)+",\"controls_visible\":"+(shown?"true":"false")+",\"responsive\":"+(answering?"true":"false")+",\"worst_wm_null_ms\":"+std::to_string(worst));
        return shown;
    }
    bool open_reading(const std::string& label) {
        const auto controls=find(pid(),Role::controls,true);if(!controls)return false;
        const bool refreshed=uia.invoke_button(controls,L"Refresh whole-screen OCR");
        const bool ready=refreshed && wait_until([&] { return uia.status(controls).starts_with(L"Snapshot ready."); },15000);
        const bool read=ready && uia.invoke_button(controls,L"Open the separate reading document");
        const bool shown=read && wait_until([&] { return find(pid(),Role::reading,true)!=nullptr; },5000);
        emit("{\"event\":\"visual_publication_diagnostics\",\"stage\":"+std::to_string(reinterpret_cast<std::uintptr_t>(GetPropW(controls,L"OkuReadPrototype.VisualFailureStage")))+",\"detail\":"+std::to_string(reinterpret_cast<std::uintptr_t>(GetPropW(controls,L"OkuReadPrototype.VisualFailureDetail")))+",\"error\":"+std::to_string(reinterpret_cast<std::uintptr_t>(GetPropW(controls,L"OkuReadPrototype.VisualFailureError")))+"}");
        result(label+".open",shown,"\"refresh_invoked\":"+std::string(refreshed?"true":"false")+",\"snapshot_ready\":"+(ready?"true":"false")+",\"read_invoked\":"+(read?"true":"false"));
        if(!shown)return false;
        Sleep(300);
        const auto reading=find(pid(),Role::reading,true);const auto doc=read_document(uia,reading);
        const bool exact=doc.text_ok && doc.value_ok && doc.legacy_ok && doc.text==expected_document && doc.value==expected_document && doc.legacy==expected_document && doc.type==UIA_DocumentControlTypeId;
        result(label+".reading_uia_exact",exact,"\"control_type\":"+std::to_string(doc.type)+",\"text_pattern\":"+(doc.text_ok?"true":"false")+",\"text_length\":"+std::to_string(doc.text.size())+",\"text_mismatch_at\":"+std::to_string(static_cast<long long>(mismatch(doc.text,expected_document)))+
            ",\"value_mismatch_at\":"+std::to_string(static_cast<long long>(mismatch(doc.value,expected_document)))+",\"legacy_mismatch_at\":"+std::to_string(static_cast<long long>(mismatch(doc.legacy,expected_document))));
        std::map<Role,unsigned> counts;unsigned unexpected{};const auto listed=inventory(pid(),&unexpected,&counts);
        // The generated worker has two accepted drawable lines and two refused
        // visual observations. Each accepted line now owns a bounded cluster.
        result(label+".open_inventory",unexpected==0 && counts[Role::controls]==1 && counts[Role::reading]==1 && counts[Role::options]==0 && counts[Role::overlay]==2,listed);
        if(paint_usable) {
            const auto child=GetDlgItem(reading,1001);const auto text_ink=ink(reading,client_in_window(reading,child),0);
            MENUBARINFO bar{sizeof(bar)};const bool has_menu=GetMenuBarInfo(reading,OBJID_MENU,0,&bar)!=FALSE;const auto menu_ink=has_menu?ink(reading,to_window(reading,bar.rcBar),0):Ink{};
            const auto controls_ink=ink(controls,client_in_window(controls,controls),0);
            result(label+".rendered_content",text_ink.printed && text_ink.ink>40 && has_menu && menu_ink.ink>10 && controls_ink.printed && controls_ink.ink>200,
                ink_json("reading_text",text_ink)+","+ink_json("reading_menu",menu_ink)+","+ink_json("controls",controls_ink));
        }
        return exact;
    }
    void verify_closed(const std::string& label,long long started) {
        const bool hidden=wait_until([&] { for(const auto& w:windows_of(pid()))if(w.visible && role(w)!=Role::system_input_helper)return false;return true; },3000);const auto elapsed=now_ms()-started;
        long long worst{};const bool answering=responsive(pid(),worst);const bool running=app.alive();
        const auto reading=find(pid(),Role::reading);const auto doc=reading?read_document(uia,reading):DocumentRead{};
        result(label+".closed_all",hidden && answering && running && doc.text_ok && doc.text.empty(),"\"elapsed_ms\":"+std::to_string(elapsed)+",\"responsive\":"+(answering?"true":"false")+",\"worst_wm_null_ms\":"+std::to_string(worst)+
            ",\"tray_process_running\":"+(running?"true":"false")+",\"reading_cleared\":"+(doc.text_ok && doc.text.empty()?"true":"false")+","+inventory(pid()));
    }
    void close_case(const std::string& name,const std::function<bool()>& close) {
        const std::string label="cycle"+std::to_string(++cycle)+"."+name;
        if(!ensure_running() || !reopen()) { result(label+".precondition",false,"");return; }
        if(!open_reading(label))return;
        const auto started=now_ms();const bool sent=close();
        if(!sent) { result(label+".command_sent",false,"");return; }
        verify_closed(label,started);
    }
    void close_matrix() {
        const auto reading=[&] { return find(pid(),Role::reading,true); };const auto controls=[&] { return find(pid(),Role::controls,true); };
        close_case("reading_window_pattern_close",[&] { return uia.close_window(reading()); });
        close_case("reading_wm_syscommand_sc_close",[&] { return PostMessageW(reading(),WM_SYSCOMMAND,SC_CLOSE,0)!=FALSE; });
        close_case("reading_wm_close",[&] { return PostMessageW(reading(),WM_CLOSE,0,0)!=FALSE; });
        close_case("reading_escape_key_message",[&] { return PostMessageW(GetDlgItem(reading(),1001),WM_KEYDOWN,VK_ESCAPE,0x00010001)!=FALSE; });
        close_case("reading_menu_close_command",[&] { return PostMessageW(reading(),WM_COMMAND,MAKEWPARAM(1006,0),0)!=FALSE; });
        close_case("controls_window_pattern_close",[&] { return uia.close_window(controls()); });
        close_case("controls_wm_syscommand_sc_close",[&] { return PostMessageW(controls(),WM_SYSCOMMAND,SC_CLOSE,0)!=FALSE; });
        close_case("controls_wm_close",[&] { return PostMessageW(controls(),WM_CLOSE,0,0)!=FALSE; });
        close_case("controls_close_button_uia",[&] { return uia.invoke_button(controls(),L"Close overlay and stop OCR; keep OkuRead in the tray"); });
    }
    void options_cycle() {
        if(!ensure_running() || !reopen()) { result("options.precondition",false,"");return; }
        const auto controls=find(pid(),Role::controls,true);RECT first{};HWND original_window{};
        const std::vector<std::pair<std::string,std::function<bool(HWND)>>> closes{
            {"window_pattern_close",[&](HWND w) { return uia.close_window(w); }},{"wm_syscommand_sc_close",[](HWND w) { return PostMessageW(w,WM_SYSCOMMAND,SC_CLOSE,0)!=FALSE; }},
            {"close_options_button_uia",[&](HWND w) { return uia.invoke_button(w,L"Close options"); }},{"escape_key_message",[&](HWND w) { return uia.escape_focused(w,L"Close options"); }}};
        for(size_t i=0;i<closes.size();++i) {
            const std::string label="options."+std::to_string(i+1)+"."+closes[i].first;
            const bool opened=uia.invoke_button(controls,L"Options…") && wait_until([&] { return find(pid(),Role::options,true)!=nullptr; },3000);
            const auto options=find(pid(),Role::options,true);RECT bounds{};if(options)GetWindowRect(options,&bounds);if(i==0) { first=bounds;original_window=options; }
            const bool same_size=options==original_window && bounds.right-bounds.left==first.right-first.left && bounds.bottom-bounds.top==first.bottom-first.top && bounds.right-bounds.left>=200 && bounds.bottom-bounds.top>=150;
            Ink content{};if(paint_usable && options)content=ink(options,client_in_window(options,options),0);
            std::map<Role,unsigned> counts;unsigned unexpected{};const auto listed=inventory(pid(),&unexpected,&counts);
            result(label+".open",opened && same_size && unexpected==0 && counts[Role::options]==1 && (!paint_usable || content.ink>200),"\"width\":"+std::to_string(bounds.right-bounds.left)+",\"height\":"+std::to_string(bounds.bottom-bounds.top)+","+ink_json("options",content)+","+listed);
            if(!options)continue;
            const bool sent=closes[i].second(options);
            const bool hidden=sent && wait_until([&] { return find(pid(),Role::options,true)==nullptr; },3000);
            long long worst{};const bool answering=responsive(pid(),worst);const bool controls_kept=find(pid(),Role::controls,true)!=nullptr;
            Ink after{};if(paint_usable && controls_kept)after=ink(controls,client_in_window(controls,controls),0);
            unsigned stray{};const auto remaining=inventory(pid(),&stray);
            result(label+".close",hidden && answering && controls_kept && stray==0 && (!paint_usable || after.ink>200),"\"sent\":"+std::string(sent?"true":"false")+",\"responsive\":"+(answering?"true":"false")+",\"worst_wm_null_ms\":"+std::to_string(worst)+","+ink_json("controls_after",after)+","+remaining);
        }
        if(const auto c=find(pid(),Role::controls,true))uia.invoke_button(c,L"Close overlay and stop OCR; keep OkuRead in the tray");
    }
    void polish() {
        if(!ensure_running() || !reopen() || !open_reading("polish")) { result("polish.precondition",false,"");return; }
        const auto controls=find(pid(),Role::controls,true),reading=find(pid(),Role::reading,true);
        // Put the reading window over the known generated plates. No physical
        // input or foreground-window inspection is needed on this desktop.
        result("polish.move_over_fixture",SetWindowPos(reading,HWND_TOPMOST,17,19,600,400,SWP_NOACTIVATE)!=FALSE,"");
        for(int i=0;i<4;++i) {
            const bool enabled=i%2==0;const bool toggled=uia.toggle(controls);Sleep(100);
            unsigned overlays{};bool clipped=true,style=true;
            for(const auto& candidate:windows_of(pid())) {
            if(role(candidate)!=Role::overlay || !candidate.visible)continue;++overlays;
            const auto overlay=candidate.handle;const auto region=CreateRectRgn(0,0,0,0);RECT overlay_box{},document_box{};
            if(region && GetWindowRect(overlay,&overlay_box) && GetWindowRect(reading,&document_box) && GetWindowRgn(overlay,region)!=ERROR) {
                OffsetRect(&document_box,-overlay_box.left,-overlay_box.top);const auto occupied=CreateRectRgnIndirect(&document_box),overlap=CreateRectRgn(0,0,0,0);
                clipped=occupied && overlap && CombineRgn(overlap,region,occupied,RGN_AND)==NULLREGION && clipped;
                if(occupied)DeleteObject(occupied);if(overlap)DeleteObject(overlap);
                style=(((GetWindowLongPtrW(overlay,GWL_EXSTYLE)&WS_EX_TRANSPARENT)==0)==enabled) && style;
            }else clipped=style=false;
            if(region)DeleteObject(region);
            }
            result("polish.toggle_and_window_holes."+std::to_string(i),toggled && overlays==2 && clipped && style,"\"enabled\":"+std::string(enabled?"true":"false")+",\"clusters\":"+std::to_string(overlays)+",\"native_style_matches\":"+(style?"true":"false")+",\"own_window_excluded\":"+(clipped?"true":"false"));
        }
        for(const int points:{12,48,72}) {
            const bool opened=uia.invoke_button(controls,L"Options…") && wait_until([&] { return find(pid(),Role::options,true)!=nullptr; },3000);const auto options=find(pid(),Role::options,true);
            const bool changed=opened && uia.font(options,points);Sleep(150);const bool hidden=changed && uia.invoke_button(options,L"Close options") && wait_until([&] { return !find(pid(),Role::options,true); },3000);
            const bool pinned=hidden && uia.button_inside(controls,L"Close overlay and stop OCR; keep OkuRead in the tray") && uia.button_inside(controls,L"Quit OkuRead") && uia.button_inside(controls,L"Refresh whole-screen OCR") && uia.button_inside(controls,L"Open the separate reading document");
            const auto doc=read_document(uia,reading);Ink painted{};if(paint_usable)painted=ink(reading,client_in_window(reading,GetDlgItem(reading,1001)),0);
            result("polish.large_font."+std::to_string(points),pinned && doc.text==expected_document && (!paint_usable || painted.ink>40),"\"font_set\":"+std::string(changed?"true":"false")+",\"commands_inside_client\":"+(pinned?"true":"false")+","+ink_json("reading",painted));
        }
        const auto started=now_ms();const bool closed=uia.invoke_button(controls,L"Close overlay and stop OCR; keep OkuRead in the tray");if(closed)verify_closed("polish.close_after_toggles_and_fonts",started);else result("polish.close_after_toggles_and_fonts",false,"");
    }
    void quit() {
        if(!ensure_running() || !reopen()) { result("quit.precondition",false,"");return; }
        const auto worker_before=children_of(pid());const auto controls=find(pid(),Role::controls,true);
        const bool opened=uia.invoke_button(controls,L"Options…") && wait_until([&] { return find(pid(),Role::options,true)!=nullptr; },3000);
        const auto started=now_ms();const bool invoked=opened && uia.invoke_button(find(pid(),Role::options,true),L"Quit OkuRead");
        const bool exited=invoked && WaitForSingleObject(app.process.hProcess,8000)==WAIT_OBJECT_0;DWORD code=259;GetExitCodeProcess(app.process.hProcess,&code);const auto elapsed=now_ms()-started;
        bool workers_gone=true;for(const auto child:worker_before) { const auto h=OpenProcess(SYNCHRONIZE,FALSE,child);if(h) { workers_gone=workers_gone && WaitForSingleObject(h,3000)==WAIT_OBJECT_0;CloseHandle(h); } }
        result("quit.options_quit",exited && code==0 && workers_gone,"\"elapsed_ms\":"+std::to_string(elapsed)+",\"exit_code\":"+std::to_string(code)+",\"children_before\":"+std::to_string(worker_before.size())+",\"children_exited\":"+(workers_gone?"true":"false"));
        app.stop();
    }
};
}

int wmain(int argc,wchar_t** argv) {
    if(argc!=2)return 2;const std::wstring scenario=argv[1];if(scenario!=L"matrix" && scenario!=L"matrix-at" && scenario!=L"smoke" && scenario!=L"watchdog" && scenario!=L"polish" && scenario!=L"options")return 2;
    // Fail closed before any window exists.
    if(!on_isolated_test_desktop()) { emit("{\"event\":\"isolation_refused\",\"desktop\":\""+json(thread_desktop_name())+"\"}");return 77; }
    emit("{\"event\":\"isolation_verified\",\"desktop\":\""+json(thread_desktop_name())+"\",\"receives_input\":false,\"scenario\":\""+json(scenario)+"\"}");
    if(scenario==L"watchdog") { emit("{\"event\":\"intentional_driver_stall\"}");Sleep(INFINITE);return 99; }
    int code=1;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);Driver driver;
        winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),driver.uia.automation.put_void()));
        wchar_t self[MAX_PATH]{};GetModuleFileNameW(nullptr,self,MAX_PATH);std::wstring path(self);driver.app.path=path.substr(0,path.find_last_of(L"\\/")+1)+L"oku_read.exe";
        driver.paint_usable=paint_method_controls();
        winrt::com_ptr<AtLoad> at;
        if(scenario==L"matrix-at") {
            if(!driver.ensure_running())return 1;at=winrt::make_self<AtLoad>();at->pid=driver.pid();
            // Subscribe only below our own three HWNDs. Global desktop/focus
            // subscriptions could inspect unrelated applications and are not
            // necessary to exercise this application's publication teardown.
            for(const auto wanted:{Role::controls,Role::reading,Role::options}) {
                const auto root=driver.uia.element(find(driver.pid(),wanted));if(!root)winrt::throw_hresult(E_UNEXPECTED);
                for(const EVENTID id:{UIA_Window_WindowOpenedEventId,UIA_Text_TextSelectionChangedEventId,UIA_Text_TextChangedEventId,UIA_LiveRegionChangedEventId,UIA_SystemAlertEventId})
                    winrt::check_hresult(driver.uia.automation->AddAutomationEventHandler(id,root.get(),TreeScope_Subtree,nullptr,at.get()));
                PROPERTYID names=UIA_NamePropertyId;
                winrt::check_hresult(driver.uia.automation->AddPropertyChangedEventHandlerNativeArray(root.get(),TreeScope_Subtree,nullptr,at.get(),&names,1));
            }
        }
        if(scenario==L"smoke")driver.close_case("reading_wm_close",[&] { return PostMessageW(find(driver.pid(),Role::reading,true),WM_CLOSE,0,0)!=FALSE; });
        else if(scenario==L"polish")driver.polish();
        else if(scenario==L"options")driver.options_cycle();
        else { driver.close_matrix();driver.options_cycle(); }driver.quit();
        if(at) { driver.uia.automation->RemoveAllEventHandlers();result("at_load_observed",at->events.load()>0 && at->queries.load()>0, "\"events\":"+std::to_string(at->events.load())+",\"text_queries\":"+std::to_string(at->queries.load())+",\"errors\":"+std::to_string(at->errors.load())); }
        driver.app.stop();code=failures?1:0;
    }catch(const winrt::hresult_error& error) { emit("{\"event\":\"driver_error\",\"hresult\":"+std::to_string(static_cast<unsigned long>(error.code().value))+"}");code=1; }
    catch(...) { emit("{\"event\":\"driver_error\"}");code=1; }
    emit("{\"event\":\"driver_result\",\"failures\":"+std::to_string(failures)+",\"exit_code\":"+std::to_string(code)+"}");
    return code;
}
