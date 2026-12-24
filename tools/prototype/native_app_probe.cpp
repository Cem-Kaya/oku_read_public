// Private generated-data oracle. Never reads an owner/game window or captures a screen.
#include "snapshot_wire.hpp"
#include "app_icon.hpp"
#include "process.hpp"
#include "reading_blocks.hpp"
#include "isolated_desktop.hpp"
#include "native_workflow.hpp"
#include <ole2.h>
#include <uiautomation.h>
#include <oleacc.h>
#include <winrt/base.h>
#include <array>
#include <cmath>
#include <commctrl.h>
#include <cstdio>
#include <optional>
#include <set>
#include <vector>
#include <string_view>

namespace {
using namespace okuread::native_app;using winrt::com_ptr;
struct Text{BSTR value{};~Text(){SysFreeString(value);}std::wstring str()const{return value?std::wstring(value,SysStringLen(value)):std::wstring{};}};
HWND root(DWORD pid,const wchar_t* expected){
    struct Context{DWORD pid;const wchar_t* type;HWND result{};} c{pid,expected};
    EnumWindows([](HWND window,LPARAM data)->BOOL{auto& c=*reinterpret_cast<Context*>(data);DWORD pid{};GetWindowThreadProcessId(window,&pid);
        if(pid==c.pid){wchar_t name[128]{};GetClassNameW(window,name,128);if(std::wstring_view(name)==c.type){c.result=window;return FALSE;}}return TRUE;},reinterpret_cast<LPARAM>(&c));
    require(c.result!=nullptr,"Expected application window missing.");return c.result;
}
com_ptr<IUIAutomationElement> element(IUIAutomation* client,HWND hwnd){com_ptr<IUIAutomationElement> value;winrt::check_hresult(client->ElementFromHandle(hwnd,value.put()));return value;}
std::wstring name(IUIAutomationElement* value){Text text;winrt::check_hresult(value->get_CurrentName(&text.value));return text.str();}
// What an MSAA client (NVDA and JAWS on stock buttons) is given as the description.
std::wstring msaa_description(HWND hwnd){
    com_ptr<IAccessible> object;
    winrt::check_hresult(AccessibleObjectFromWindow(hwnd,static_cast<DWORD>(OBJID_CLIENT),__uuidof(IAccessible),object.put_void()));
    VARIANT self{};self.vt=VT_I4;self.lVal=CHILDID_SELF;Text text;
    require(SUCCEEDED(object->get_accDescription(self,&text.value)),"MSAA description is unavailable.");return text.str();
}
std::wstring normalized(std::wstring text){
    std::wstring result;for(std::size_t i=0;i<text.size();++i){if(text[i]==L'\r'){if(i+1<text.size() && text[i+1]==L'\n')continue;result+=L'\n';}else result+=text[i];}
    return result;
}
unsigned ink(HWND target){
    const auto parent=GetAncestor(target,GA_ROOT);DWORD_PTR done{};
    require(SendMessageTimeoutW(parent,WM_APP+143,GetDlgCtrlID(target),0,SMTO_ABORTIFHUNG,2500,&done)!=0,"Private paint call stalled.");
    require(GetPropW(parent,L"OkuRead.Test.PaintVerified")!=nullptr,"Paint method control failed.");
    return static_cast<unsigned>(reinterpret_cast<UINT_PTR>(GetPropW(parent,L"OkuRead.Test.PaintPixels")));
}
std::vector<std::uint32_t> icon_pixels(HICON icon,int width,int height){
    require(icon!=nullptr,"Application icon missing.");
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;
    info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* pixels{};const auto bitmap=CreateDIBSection(nullptr,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    const auto dc=CreateCompatibleDC(nullptr);require(bitmap && dc && pixels,"Icon inspection surface failed.");
    const auto old=SelectObject(dc,bitmap);std::fill_n(static_cast<std::uint32_t*>(pixels),width*height,0U);
    const bool drawn=DrawIconEx(dc,0,0,icon,width,height,0,nullptr,DI_NORMAL)!=FALSE;
    std::vector<std::uint32_t> result(static_cast<std::uint32_t*>(pixels),static_cast<std::uint32_t*>(pixels)+width*height);
    SelectObject(dc,old);DeleteDC(dc);DeleteObject(bitmap);require(drawn,"Application icon could not draw.");return result;
}
void inspect_icons(HWND window){
    const auto dpi=GetDpiForWindow(window);
    for(const auto is_small:{false,true}){
        const auto width=GetSystemMetricsForDpi(is_small?SM_CXSMICON:SM_CXICON,dpi),height=GetSystemMetricsForDpi(is_small?SM_CYSMICON:SM_CYICON,dpi);
        DWORD_PTR actual{};require(SendMessageTimeoutW(window,WM_GETICON,is_small?ICON_SMALL:ICON_BIG,dpi,SMTO_ABORTIFHUNG,2500,&actual)!=0,"Application icon inspection stalled.");
        require(actual!=0,"Window has no explicit application icon.");
        require(icon_pixels(reinterpret_cast<HICON>(actual),width,height)==icon_pixels(app_icon(width,height),width,height),"Window icon differs from the selected artwork.");
    }
}
std::vector<std::byte> input(){std::vector<std::byte> data;std::array<std::byte,65536> part{};DWORD got{};while(ReadFile(GetStdHandle(STD_INPUT_HANDLE),part.data(),static_cast<DWORD>(part.size()),&got,nullptr) && got){require(data.size()+got<=maximum_native_snapshot,"Probe input exceeds its bound.");data.insert(data.end(),part.begin(),part.begin()+got);}return data;}
}
int wmain(int argc,wchar_t** argv){
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    bool overlay_order{},reading_caption{},document_size{},document_narrow{};
    auto expected_keys=okuread::prototype::default_shortcuts;
    std::optional<std::wstring> notice_text;
    DWORD pid{},doc_pid{};unsigned invoke{};std::optional<std::array<int,3>> toolbar_expected;std::optional<std::wstring> refresh_choice;unsigned toggle{},work_width{},work_height{},settings_option{};bool settings_shortcuts{};bool shortcuts_check{},settings_check{},settings_keys{},geometry{},forced_contrast{},strip_keys{},preparation_check{},preparation_keys{};bool busy{},hold_range{},hold_live_range{},wrong{},main_only{},move_controls{},hold_retired{},hold_retained{},horizontal{};
    try{for(int i=1;i<argc;++i){const std::wstring_view arg(argv[i]);if(arg==L"--pid" && i+1<argc)pid=std::stoul(argv[++i]);else if(arg==L"--document-pid" && i+1<argc)doc_pid=std::stoul(argv[++i]);
        else if(arg==L"--hold-overlay" && i+1<argc){const std::wstring_view mode(argv[++i]);if(mode==L"retired")hold_retired=true;else if(mode==L"retained")hold_retained=true;else return 77;}
        else if(arg==L"--toolbar" && i+3<argc){std::array<int,3> v{};for(auto& x:v)x=std::stoi(argv[++i]);toolbar_expected=v;}
        else if(arg==L"--toggle" && i+1<argc)toggle=std::stoul(argv[++i]);
        else if(arg==L"--settings-option" && i+1<argc)settings_option=std::stoul(argv[++i]);
        else if(arg==L"--settings")settings_check=true;else if(arg==L"--settings-keys")settings_keys=true;else if(arg==L"--geometry")geometry=true;else if(arg==L"--forced-contrast")forced_contrast=true;
        else if(arg==L"--refresh-choice" && i+1<argc)refresh_choice=argv[++i];
        else if(arg==L"--strip-keys")strip_keys=true;
        else if(arg==L"--overlay-order")overlay_order=true;
        else if(arg==L"--reading-caption")reading_caption=true;
        else if(arg==L"--document-size")document_size=true;
        else if(arg==L"--document-narrow")document_narrow=true;
        else if(arg==L"--notice-text" && i+1<argc)notice_text=argv[++i];
        else if(arg==L"--shortcuts")shortcuts_check=true;
        else if(arg==L"--expected-shortcuts" && i+1<argc){
            const std::wstring_view text(argv[++i]);
            std::string encoded;
            for(const auto c:text){if(c>127)return 77;encoded+=static_cast<char>(c);}
            const auto keys=okuread::prototype::parse_shortcuts(encoded);
            if(!keys)return 77;
            expected_keys=*keys;
        }
        else if(arg==L"--settings-shortcuts")settings_shortcuts=true;
        else if(arg==L"--preparation")preparation_check=true;
        else if(arg==L"--preparation-keys"){preparation_check=true;preparation_keys=true;}
        else if(arg==L"--work" && i+2<argc){work_width=std::stoul(argv[++i]);work_height=std::stoul(argv[++i]);}
        else if(arg==L"--invoke" && i+1<argc)invoke=std::stoul(argv[++i]);else if(arg==L"--horizontal")horizontal=true;else if(arg==L"--busy")busy=true;else if(arg==L"--hold-range")hold_range=true;else if(arg==L"--hold-live-range")hold_live_range=true;else if(arg==L"--wrong-text")wrong=true;else if(arg==L"--main-only")main_only=true;else if(arg==L"--move-controls")move_controls=true;else return 77;}
        require(pid!=0,"Probe PID missing.");winrt::init_apartment(winrt::apartment_type::multi_threaded);com_ptr<IUIAutomation> client;winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),client.put_void()));
        const auto controls=root(pid,L"OkuReadSourceLinesControl-v1");
        if(doc_pid && notice_text){
            const auto window=root(doc_pid,L"OkuReadNativeDocument-v1");
            const auto edit=GetDlgItem(window,1001);
            require(edit && GetPropW(window,L"OkuRead.Document.NoText"),"Reading notice is missing.");
            const auto value=element(client.get(),edit);
            require(name(value.get())==L"Read status","Reading notice name differs.");
            // The line is the notice's own text; a description repeating it is spoken twice.
            require(msaa_description(edit).find(*notice_text)==std::wstring::npos,"Reading notice description repeats its text.");
            com_ptr<IUIAutomationTextPattern> pattern;
            winrt::check_hresult(value->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),pattern.put_void()));
            require(static_cast<bool>(pattern),"Reading notice has no Text pattern.");
            com_ptr<IUIAutomationTextRange> range;
            winrt::check_hresult(pattern->get_DocumentRange(range.put()));
            Text text;
            winrt::check_hresult(range->GetText(-1,&text.value));
            const auto actual=normalized(text.str());
            require(actual==*notice_text || actual==*notice_text+L'\n',"Reading notice text differs.");
            std::puts("{\"event\":\"native_document_notice_accessibility\",\"passed\":true}");
            return 0;
        }
        if(overlay_order){
            struct Hosts {DWORD pid;std::vector<HWND> windows;} hosts{pid,{}};
            EnumWindows([](HWND window,LPARAM data)->BOOL{
                auto& h=*reinterpret_cast<Hosts*>(data);DWORD owner{};GetWindowThreadProcessId(window,&owner);
                wchar_t type[128]{};GetClassNameW(window,type,128);
                if(owner==h.pid && std::wstring_view(type)==L"OkuReadSourceReadingBlock-v1" && IsWindowVisible(window))h.windows.push_back(window);
                return TRUE;
            },reinterpret_cast<LPARAM>(&hosts));
            require(!hosts.windows.empty(),"No reading hosts for order check.");unsigned total{};
            com_ptr<IUIAutomationCondition> all;winrt::check_hresult(client->CreateTrueCondition(all.put()));
            for(const auto host:hosts.windows){
                std::vector<HWND> desired;std::set<int> ids;std::size_t previous{};
                for(auto child=GetWindow(host,GW_CHILD);child;child=GetWindow(child,GW_HWNDNEXT))if(IsWindowVisible(child)){
                    const auto index=reinterpret_cast<UINT_PTR>(GetPropW(child,L"OkuReadBlocks.Index"));if(!index)continue;
                    require(index>previous,"Retained child order differs from reading order.");previous=index;
                    require(ids.insert(GetDlgCtrlID(child)).second,"Retained children have duplicate AutomationIds.");desired.push_back(child);
                }
                com_ptr<IUIAutomationElementArray> descendants;winrt::check_hresult(element(client.get(),host)->FindAll(TreeScope_Descendants,all.get(),descendants.put()));
                int count{};winrt::check_hresult(descendants->get_Length(&count));std::vector<HWND> seen;
                for(int i=0;i<count;++i){com_ptr<IUIAutomationElement> item;winrt::check_hresult(descendants->GetElement(i,item.put()));
                    UIA_HWND handle{};winrt::check_hresult(item->get_CurrentNativeWindowHandle(&handle));const auto hwnd=reinterpret_cast<HWND>(handle);
                    if(std::find(desired.begin(),desired.end(),hwnd)!=desired.end())seen.push_back(hwnd);
                }
                require(seen==desired,"UIA enumeration differs from retained reading order.");total+=static_cast<unsigned>(desired.size());
            }
            std::printf("{\"event\":\"retained_reading_order\",\"passed\":true,\"uia_order\":true,\"unique_ids\":true,\"targets\":%u}\n",total);return 0;
        }
        if(preparation_check){
            const auto popup=root(pid,L"OkuReadPreparation-v1");
            require(IsWindowVisible(popup)!=FALSE,"Preparation window is hidden.");
            const auto body=GetDlgItem(popup,1206);
            const auto bar=GetDlgItem(body,1202),cancel=GetDlgItem(popup,1203),status=GetDlgItem(body,1201);
            require(bar && cancel && status,"Preparation control is missing.");
            const auto heading=GetDlgItem(body,1204),help=GetDlgItem(body,1205),detail=GetDlgItem(body,1207);
            require(heading && help && detail,"Preparation setup guidance is missing.");
            require(name(element(client.get(),heading).get())==L"One-time setup for this GPU" &&
                    name(element(client.get(),help).get())==L"This can take several minutes. Works offline.\r\nEsc cancels. Refresh continues later. Completed steps are kept. F6 returns to the controls.",
                    "Preparation setup guidance is not accessible.");
            DWORD affinity{};require(GetWindowDisplayAffinity(popup,&affinity) && affinity==WDA_EXCLUDEFROMCAPTURE,"Preparation is not excluded from capture.");
            const auto progress=element(client.get(),bar);CONTROLTYPEID role{};progress->get_CurrentControlType(&role);
            require(role==UIA_ProgressBarControlTypeId && name(progress.get())==L"Completed setup steps","Progress role/name differs.");
            com_ptr<IUIAutomationRangeValuePattern> range;
            winrt::check_hresult(progress->GetCurrentPatternAs(UIA_RangeValuePatternId,__uuidof(IUIAutomationRangeValuePattern),range.put_void()));
            double value{},minimum{},maximum{};BOOL read_only{};
            range->get_CurrentValue(&value);range->get_CurrentMinimum(&minimum);range->get_CurrentMaximum(&maximum);range->get_CurrentIsReadOnly(&read_only);
            require(minimum==0 && maximum>=2 && maximum<=64 && value>=0 && value<maximum && read_only,"Progress range differs from completed components.");
            const auto expected_count=std::to_wstring(static_cast<unsigned>(value))+L" of "+
                std::to_wstring(static_cast<unsigned>(maximum))+L" steps complete";
            require(name(element(client.get(),GetDlgItem(body,1207)).get())==expected_count,"Setup step count differs from the progress bar.");
            {
                // UI council round 6: the time row under the count is an ordinary visible
                // line. No control on the card is empty or a pixel in size; the count stays
                // silent, and the time row is the polite line said once a minute.
                const auto live_setting=[&](HWND item){
                    VARIANT value{};VariantInit(&value);
                    winrt::check_hresult(element(client.get(),item)->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&value));
                    const long result=value.vt==VT_I4?value.lVal:0;VariantClear(&value);return result;
                };
                const auto count_row=GetDlgItem(body,1207),time_row=GetDlgItem(body,1208);
                require(time_row!=nullptr,"Setup time row is missing.");
                require(live_setting(count_row)==0,"The step count must not be a live region.");
                wchar_t shown[96]{};GetWindowTextW(time_row,shown,96);const std::wstring time_text=shown;
                if(IsWindowVisible(time_row)){
                    RECT count_box{},time_box{};GetWindowRect(count_row,&count_box);GetWindowRect(time_row,&time_box);
                    require(time_text.ends_with(L" so far") && time_text.find(L" 0 ")==std::wstring::npos && !time_text.starts_with(L"0 ") &&
                            name(element(client.get(),time_row).get())==time_text,"Setup time row is not named by its visible text.");
                    require(live_setting(time_row)==1,"Setup time row is not a polite live region.");
                    require(time_box.top>=count_box.bottom && time_box.left==count_box.left && time_box.right==count_box.right &&
                            time_box.bottom-time_box.top>=count_box.bottom-count_box.top-1,"Setup time row is not a full line under the count.");
                }else require(time_text.empty(),"A hidden setup time row holds text.");
                struct Lines{bool whole{true};} lines;
                EnumChildWindows(popup,[](HWND item,LPARAM data)->BOOL{
                    wchar_t kind[32]{};GetClassNameW(item,kind,32);
                    if(_wcsicmp(kind,L"Static")!=0 || !IsWindowVisible(item))return TRUE;
                    RECT box{};GetWindowRect(item,&box);
                    if(GetWindowTextLengthW(item)==0 || box.right-box.left<8 || box.bottom-box.top<8)reinterpret_cast<Lines*>(data)->whole=false;
                    return TRUE;
                },reinterpret_cast<LPARAM>(&lines));
                require(lines.whole,"The setup card has an empty or pixel-sized text control.");
            }
            const auto live=element(client.get(),status);VARIANT setting{};VariantInit(&setting);
            winrt::check_hresult(live->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&setting));
            const bool polite=setting.vt==VT_I4 && setting.lVal==1;VariantClear(&setting); // UIA LiveSetting: Polite.
            require(polite && name(live.get()).find(L"text detection")!=std::wstring::npos,"Preparation status is not a named polite live region.");
            const auto action=element(client.get(),cancel);BOOL enabled{},focusable{};
            action->get_CurrentIsEnabled(&enabled);action->get_CurrentIsKeyboardFocusable(&focusable);
            require(name(action.get())==L"Cancel" && enabled && focusable,"Preparation Cancel is not accessible.");
            // Heard in the card's own words: "setup" and "steps", as on screen.
            Text cancel_help;winrt::check_hresult(action->get_CurrentHelpText(&cancel_help.value));
            require(cancel_help.str()==L"Esc cancels. Refresh continues later. Completed steps are kept. F6 returns to the controls." && msaa_description(cancel)==cancel_help.str(),
                    "Setup Cancel keyboard guidance differs between UIA and MSAA.");
            RECT frame{};GetWindowRect(popup,&frame);MONITORINFO monitor{sizeof(monitor)};require(GetMonitorInfoW(MonitorFromWindow(popup,MONITOR_DEFAULTTONEAREST),&monitor),"Preparation monitor missing.");
            require(frame.left>=monitor.rcWork.left && frame.top>=monitor.rcWork.top && frame.right<=monitor.rcWork.right && frame.bottom<=monitor.rcWork.bottom,"Preparation leaves work area.");
            if(work_width)require(static_cast<unsigned>(frame.right-frame.left)<=work_width && static_cast<unsigned>(frame.bottom-frame.top)<=work_height,"Preparation exceeds test work area.");
            const auto activate=[&]{DWORD_PTR sent{};require(SendMessageTimeoutW(controls,WM_APP+150,2102,0,SMTO_ABORTIFHUNG,2000,&sent),"Preparation keyboard focus request stalled.");};
            if(work_width){
                // Check the control view from the popup, as an AT client traversing
                // the new scroll viewport would. Direct HWND access skips ancestry.
                com_ptr<IUIAutomationCondition> condition;
                winrt::check_hresult(client->get_ControlViewCondition(condition.put()));
                com_ptr<IUIAutomationElementArray> descendants;
                winrt::check_hresult(element(client.get(),popup)->FindAll(TreeScope_Descendants,condition.get(),descendants.put()));
                int count{};
                winrt::check_hresult(descendants->get_Length(&count));
                std::vector<HWND> seen;
                for(int i=0;i<count;++i){
                    com_ptr<IUIAutomationElement> child;
                    winrt::check_hresult(descendants->GetElement(i,child.put()));
                    UIA_HWND handle{};
                    winrt::check_hresult(child->get_CurrentNativeWindowHandle(&handle));
                    const auto hwnd=reinterpret_cast<HWND>(handle);
                    if(hwnd==heading || hwnd==status || hwnd==bar || hwnd==detail || hwnd==help || hwnd==cancel)seen.push_back(hwnd);
                    if(hwnd==bar){
                        CONTROLTYPEID type{};
                        winrt::check_hresult(child->get_CurrentControlType(&type));
                        require(type==UIA_ProgressBarControlTypeId,"Setup progress lost its role during tree discovery.");
                    }
                }
                require(seen==std::vector<HWND>{heading,status,bar,detail,help,cancel},"Setup controls missing or out of reading order.");
                RECT body_box{},detail_box{},cancel_box{};
                require(GetWindowRect(body,&body_box) && GetWindowRect(detail,&detail_box) && GetWindowRect(cancel,&cancel_box),"Setup geometry missing.");
                require(detail_box.top>=body_box.top && detail_box.bottom<=body_box.bottom &&
                        detail_box.left>=body_box.left && detail_box.right<=body_box.right &&
                        body_box.bottom<=cancel_box.top,"Setup step count is clipped above Cancel.");
                activate();
                const auto scroll=[&](UINT key){
                    SendMessageW(cancel,WM_KEYDOWN,key,0);
                    SCROLLINFO info{sizeof(info),SIF_ALL};
                    require(GetScrollInfo(popup,SB_VERT,&info)!=FALSE,"Missing setup scrollbar.");
                    return info;
                };
                RECT before{},after{};GetWindowRect(cancel,&before);
                const auto end=scroll(VK_END);
                require(end.nPos>0 && end.nPos==end.nMax+1-static_cast<int>(end.nPage),"End missed the last setup page.");
                require(scroll(VK_HOME).nPos==0,"Home missed the first setup page.");
                require(scroll(VK_NEXT).nPos==std::min<int>(end.nPage,end.nPos),"Page Down missed the next setup page.");
                require(scroll(VK_PRIOR).nPos==0,"Page Up missed the first setup page.");
                const auto arrow_scroll=[&](UINT key,bool want_nonzero){
                    require(PostMessageW(cancel,WM_KEYDOWN,key,0)!=FALSE,"Setup arrow scroll post failed.");
                    PostMessageW(cancel,WM_KEYUP,key,0);
                    SCROLLINFO info{sizeof(info),SIF_ALL};
                    for(unsigned attempt=0;attempt<80;++attempt){
                        require(GetScrollInfo(popup,SB_VERT,&info)!=FALSE,"Missing setup scrollbar.");
                        if(want_nonzero?info.nPos>0:info.nPos==0)return info;
                        Sleep(5);
                    }
                    require(false,"Up/Down arrow did not scroll setup card.");return info;
                };
                (void)arrow_scroll(VK_DOWN,true);
                (void)arrow_scroll(VK_UP,false);
                GetWindowRect(cancel,&after);
                require(EqualRect(&before,&after) && before.top>=frame.top && before.bottom<=frame.bottom,"Cancel moved out of view.");
            }
            if(preparation_keys){activate();GUITHREADINFO state{sizeof(state)};require(GetGUIThreadInfo(GetWindowThreadProcessId(popup,nullptr),&state) && state.hwndFocus==cancel,"Controls shortcut did not focus Cancel.");PostMessageW(cancel,WM_KEYDOWN,VK_ESCAPE,0);}
            else if(invoke==1203){com_ptr<IUIAutomationInvokePattern> pattern;winrt::check_hresult(action->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),pattern.put_void()));winrt::check_hresult(pattern->Invoke());}
            std::puts("{\"event\":\"native_preparation_accessibility\",\"passed\":true,\"stock_progress\":true,\"live_status\":true,\"capture_excluded\":true}");return 0;
        }
        inspect_icons(controls);
        SCROLLINFO toolbar_scroll{sizeof(toolbar_scroll),SIF_ALL};
        const bool toolbar_scrolls=GetScrollInfo(controls,SB_VERT,&toolbar_scroll) && toolbar_scroll.nMax>0 && static_cast<unsigned>(toolbar_scroll.nMax+1)>toolbar_scroll.nPage;
        const auto reads_before_focus=GetPropW(controls,L"OkuRead.App.ReadStarts");
        require(!GetDlgItem(controls,1006) && !GetDlgItem(controls,1011),"Advanced controls remain on the main strip.");
        std::vector<std::pair<int,const wchar_t*>> labels{{1013,GetPropW(controls,L"OkuRead.App.Paused")?L"Resume":L"Pause"},{1005,L"Refresh"},{1009,L"Auto refresh"},{1003,L"Click through"},{1010,L"Show text"},{1007,L"Settings"},{1015,L"Report an issue"},{1014,L"Minimize controls"},{1002,L"Close overlay"}};
        const bool update_visible=IsWindowVisible(GetDlgItem(controls,1016))!=FALSE;
        if(update_visible){
            labels.insert(labels.begin()+6,{1016,L"Install OkuRead update 1.2.345"});
            require(reinterpret_cast<UINT_PTR>(GetPropW(GetDlgItem(controls,1016),L"OkuRead.Icon"))==0xE896,"Update icon differs.");
        }
        if(!settings_check && !settings_keys && !settings_option && toggle!=1108 && toggle!=1110 && toggle!=1117 && toggle!=1115 && toggle!=1150 && !GetPropW(controls,L"OkuRead.App.ControlsMinimized")){
        if(!busy){HWND previous{};for(const auto& [id,label]:labels){(void)label;const auto next=GetNextDlgTabItem(controls,previous,FALSE);require(next==GetDlgItem(controls,id),"Keyboard tab order differs from the visual action order.");previous=next;}require(GetNextDlgTabItem(controls,previous,FALSE)==GetDlgItem(controls,1013),"Keyboard tab order does not wrap.");}
        for(const auto& [id,label]:labels){const auto hwnd=GetDlgItem(controls,id);require(hwnd!=nullptr,"Application action missing.");const auto value=element(client.get(),hwnd);require(name(value.get())==label,"Action name differs.");
            if(toolbar_scrolls && IsWindowEnabled(hwnd)){
                require(okuread::prototype::on_isolated_test_desktop(),"Scroll focus probe refused the input desktop.");
                DWORD_PTR applied{};
                require(SendMessageTimeoutW(controls,WM_APP+155,reinterpret_cast<WPARAM>(hwnd),0,SMTO_ABORTIFHUNG,1000,&applied)!=0,"Private focus request did not return.");
                for(unsigned attempt=0;attempt<40;++attempt){
                    RECT box{},area{};GetWindowRect(hwnd,&box);GetClientRect(controls,&area);MapWindowPoints(controls,nullptr,reinterpret_cast<POINT*>(&area),2);
                    if(box.top>=area.top && box.bottom<=area.bottom)break;
                    Sleep(5);
                }
                GUITHREADINFO focused{sizeof(focused)};
                require(GetGUIThreadInfo(GetWindowThreadProcessId(controls,nullptr),&focused)!=FALSE && focused.hwndFocus==hwnd,"Stock toolbar control did not receive native focus.");
            }
            BOOL focusable{},enabled{},offscreen{};value->get_CurrentIsKeyboardFocusable(&focusable);value->get_CurrentIsEnabled(&enabled);value->get_CurrentIsOffscreen(&offscreen);
            require((focusable || (id==1005 && busy)) && !offscreen && (id==1005?(enabled!=FALSE)!=busy:enabled!=FALSE),"Application action unavailable.");RECT child{},area{};GetWindowRect(hwnd,&child);GetClientRect(controls,&area);MapWindowPoints(controls,nullptr,reinterpret_cast<POINT*>(&area),2);
            require(child.left>=area.left && child.top>=area.top && child.right<=area.right && child.bottom<=area.bottom,"Application action clipped.");
        }
        if(toolbar_scrolls)require(IsWindow(controls) && GetPropW(controls,L"OkuRead.App.ReadStarts")==reads_before_focus,"Focusing toolbar actions started a read or closed the window.");
        }
        const auto rects_sound=[&](HWND parent,const std::vector<int>& ids,bool enforce_work){
            RECT area{};GetClientRect(parent,&area);MapWindowPoints(parent,nullptr,reinterpret_cast<POINT*>(&area),2);
            SCROLLINFO scroll{sizeof(scroll),SIF_ALL};
            const bool scrolling=parent==controls && GetScrollInfo(parent,SB_VERT,&scroll) && scroll.nMax>0 && static_cast<unsigned>(scroll.nMax+1)>scroll.nPage;
            std::vector<RECT> seen;
            for(const auto id:ids){
                const auto item=GetDlgItem(parent,id);require(item!=nullptr,"Geometry control missing.");
                RECT box{};GetWindowRect(item,&box);wchar_t type[32]{};GetClassNameW(item,type,32);
                if(std::wstring_view(type)==L"ComboBox"){COMBOBOXINFO info{sizeof(info)};require(GetComboBoxInfo(item,&info)!=FALSE,"Combo information missing.");box.bottom=box.top+(info.rcItem.bottom-info.rcItem.top)+2*info.rcItem.top;}
                require(box.right>box.left && box.bottom>box.top,"Control has no area.");
                if(parent==controls)require(box.left>=area.left && box.right<=area.right && (scrolling || (box.top>=area.top && box.bottom<=area.bottom)),"Control is clipped.");
                for(const auto& other:seen){RECT overlap{};require(IntersectRect(&overlap,&box,&other)==FALSE,"Controls overlap.");}
                seen.push_back(box);
            }
            if(enforce_work){
                RECT frame{};GetWindowRect(parent,&frame);MONITORINFO monitor{sizeof(monitor)};
                require(GetMonitorInfoW(MonitorFromWindow(parent,MONITOR_DEFAULTTONEAREST),&monitor)!=FALSE,"Monitor missing.");
                const auto& w=monitor.rcWork;
                require(frame.left>=w.left && frame.top>=w.top && frame.right<=w.right && frame.bottom<=w.bottom,"Window leaves the work area.");
                if(work_width)require(static_cast<unsigned>(frame.right-frame.left)<=work_width && static_cast<unsigned>(frame.bottom-frame.top)<=work_height,"Window exceeds the requested work area.");
            }
        };
        if(geometry){
            std::vector<int> ids{1004};
            for(const auto& action:labels)ids.push_back(action.first);
            rects_sound(controls,ids,true);
            require(GetPropW(controls,L"OkuRead.App.ToolbarFits")!=nullptr,"Toolbar did not fit its work area.");
            require((GetWindowLongPtrW(controls,GWL_STYLE)&WS_CAPTION)==0,"Selected strip still has a second native title bar.");
            const std::array<std::pair<int,wchar_t>,6> icons{{{1005,L'\xE72C'},{1013,GetPropW(controls,L"OkuRead.App.Paused")?L'\xE768':L'\xE769'},{1007,L'\xE713'},{1015,L'\xEBE8'},{1014,L'\xE921'},{1002,L'\xE711'}}};
            for(const auto& [id,glyph]:icons)require(reinterpret_cast<UINT_PTR>(GetPropW(GetDlgItem(controls,id),L"OkuRead.Icon"))==glyph,"Selected strip icon missing.");
            const auto shape=CreateRectRgn(0,0,0,0);require(shape!=nullptr,"Shape probe allocation failed.");
            const auto region=GetWindowRgn(controls,shape);const auto rounded=region!=ERROR && !PtInRegion(shape,0,0);DeleteObject(shape);
            HIGHCONTRASTW contrast{sizeof(contrast)};
            require(SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0),"High contrast query failed.");
            const bool square=forced_contrast || (contrast.dwFlags&HCF_HIGHCONTRASTON);
            require(square ? region==ERROR : rounded,"Strip corners do not match the contrast mode.");
            if(reinterpret_cast<UINT_PTR>(GetPropW(controls,L"OkuReadLines.ControlScalePercent"))==100){
                RECT frame{};GetWindowRect(controls,&frame);const auto dpi=GetDpiForWindow(controls);
                require(frame.right-frame.left<=MulDiv(850,dpi,96) && frame.bottom-frame.top<=MulDiv(160,dpi,96),"Default toolbar exceeds the compact size budget.");
            }
            std::puts("{\"event\":\"native_toolbar_geometry\",\"passed\":true}");return 0;
        }
        if(shortcuts_check){
            // The mask the app built its texts from. A private test can clear bits,
            // as when Windows refuses a shortcut that another program holds.
            const auto mask=static_cast<unsigned>(reinterpret_cast<UINT_PTR>(GetPropW(controls,L"OkuRead.App.ShortcutHints")));
            constexpr auto none=std::wstring::npos;
            using okuread::prototype::ShortcutAction;using okuread::prototype::shortcut_of;using okuread::prototype::shortcut_registered;
            const auto check=[&](int id,ShortcutAction action){
                const auto chord=shortcut_of(expected_keys,action).chord();
                const auto hwnd=GetDlgItem(controls,id);const auto value=element(client.get(),hwnd);Text accelerator,help;
                winrt::check_hresult(value->get_CurrentAcceleratorKey(&accelerator.value));
                winrt::check_hresult(value->get_CurrentHelpText(&help.value));
                const auto spoken=msaa_description(hwnd);const bool registered=shortcut_registered(mask,action);
                // Said once. UI Automation: AcceleratorKey alone. MSAA: the start of the description.
                require(accelerator.str()==(registered?chord:L""),"UIA AcceleratorKey differs from the registered shortcut.");
                require(!help.str().empty() && help.str().find(L"Ctrl+")==none,"UIA help repeats a shortcut.");
                if(registered)require(spoken.starts_with(std::wstring(chord)+L". ") && spoken.find(L"Ctrl+",1)==none,"MSAA description does not say the shortcut once.");
                else require(spoken.find(L"Ctrl+")==none && spoken.find(L"unavailable")!=none && help.str().find(L"unavailable")!=none,"A refused shortcut is still named.");
                require(spoken.find(L"napshot")==none && help.str().find(L"napshot")==none && spoken.find(L"OCR")==none,"Help uses internal words.");
            };
            check(1013,ShortcutAction::pause);check(1005,ShortcutAction::refresh);check(1009,ShortcutAction::auto_refresh);
            check(1003,ShortcutAction::click_through);check(1010,ShortcutAction::show_text);check(1007,ShortcutAction::settings);
            check(1002,ShortcutAction::toggle_overlay);
            // Report an issue has no global shortcut: no AcceleratorKey, and its help says it asks first.
            {const auto report=GetDlgItem(controls,1015);const auto value=element(client.get(),report);Text accelerator,help;
             winrt::check_hresult(value->get_CurrentAcceleratorKey(&accelerator.value));winrt::check_hresult(value->get_CurrentHelpText(&help.value));
             require(accelerator.str().empty() && help.str().find(L"Asks first")==0 && help.str().find(L"Ctrl+")==none && msaa_description(report)==help.str(),"Report an issue help differs.");}
            // Minimize promises the configured way back only when registered.
            const auto minimize=GetDlgItem(controls,1014);Text way;
            winrt::check_hresult(element(client.get(),minimize)->get_CurrentHelpText(&way.value));
            const bool restores=shortcut_registered(mask,ShortcutAction::show_controls);
            const auto controls_chord=shortcut_of(expected_keys,ShortcutAction::show_controls).chord();
            require((way.str().find(controls_chord)!=none)==restores && (msaa_description(minimize).find(controls_chord)!=none)==restores &&
                    way.str().find(L"restores the controls")!=none,"Minimize names a way back that does not work.");
            // The strip's title is spoken when it takes focus.
            wchar_t title[128]{};GetWindowTextW(controls,title,128);
            require((std::wstring_view(title).find(shortcut_of(expected_keys,ShortcutAction::toggle_overlay).chord())!=std::wstring_view::npos)==shortcut_registered(mask,ShortcutAction::toggle_overlay),"The strip's title names a refused shortcut.");
            std::puts("{\"event\":\"native_shortcut_accessibility\",\"passed\":true,\"buttons\":10}");return 0;
        }
        if(strip_keys){
            DWORD_PTR applied{};
            require(SendMessageTimeoutW(controls,WM_APP+155,reinterpret_cast<WPARAM>(GetDlgItem(controls,1013)),0,SMTO_ABORTIFHUNG,1000,&applied)!=0,"Private focus setup failed.");
            const auto key=[&](UINT key,int expected){
                GUITHREADINFO info{sizeof(info)};
                require(GetGUIThreadInfo(GetWindowThreadProcessId(controls,nullptr),&info)!=FALSE,"Private focus missing.");
                require(PostMessageW(info.hwndFocus,WM_KEYDOWN,key,0)!=FALSE,"Private key routing failed.");
                PostMessageW(info.hwndFocus,WM_KEYUP,key,0);
                for(unsigned attempt=0;attempt<80;++attempt){GetGUIThreadInfo(GetWindowThreadProcessId(controls,nullptr),&info);if(info.hwndFocus==GetDlgItem(controls,expected))return;Sleep(5);}
                require(false,"Arrow/Home/End strip focus order differs.");
            };
            for(const auto id:{1005,1009,1003,1010,1007,1013})key(VK_RIGHT,id);
            key(VK_END,1007);key(VK_HOME,1013);key(VK_LEFT,1007);key(VK_DOWN,1013);key(VK_UP,1007);
            const auto automatic=GetDlgItem(controls,1009);
            require(SendMessageTimeoutW(controls,WM_APP+155,reinterpret_cast<WPARAM>(automatic),0,SMTO_ABORTIFHUNG,1000,&applied)!=0,"Private toggle focus failed.");
            // These controls look like buttons: Enter and Space must change
            // their state, rather than accidentally invoking Refresh.
            for(const auto vk:{VK_RETURN,VK_SPACE})for(const auto expected:{BST_CHECKED,BST_UNCHECKED}){
                PostMessageW(automatic,WM_KEYDOWN,vk,0);PostMessageW(automatic,WM_KEYUP,vk,0);
                bool changed{};
                for(unsigned attempt=0;attempt<80;++attempt){if(SendMessageW(automatic,BM_GETCHECK,0,0)==expected){changed=true;break;}Sleep(5);}
                require(changed,"Compact button keyboard toggle did not change state.");
            }
            require(GetPropW(controls,L"OkuRead.App.ReadStarts")==reads_before_focus,"Navigation started OCR.");
            std::puts("{\"event\":\"native_strip_keyboard\",\"passed\":true}");return 0;
        }
        if(toolbar_expected){
            const std::array<int,3> ids{1009,1003,1010};
            for(std::size_t i=0;i<3;++i){
                const auto value=element(client.get(),GetDlgItem(controls,ids[i]));CONTROLTYPEID type{};value->get_CurrentControlType(&type);
                require(type==UIA_CheckBoxControlTypeId,"Switch is not a stock checkbox.");
                com_ptr<IUIAutomationTogglePattern> pattern;winrt::check_hresult(value->GetCurrentPatternAs(UIA_TogglePatternId,__uuidof(IUIAutomationTogglePattern),pattern.put_void()));
                require(static_cast<bool>(pattern),"Switch has no Toggle pattern.");
                ToggleState state{};winrt::check_hresult(pattern->get_CurrentToggleState(&state));
                require(state==((*toolbar_expected)[i]?ToggleState_On:ToggleState_Off),"Toggle state differs from the expected state.");
                const auto label=name(value.get());require(label.find(L" On")==label.npos && label.find(L" Off")==label.npos,"State leaked into the accessible name.");
            }
            for(const auto id:{1004}){CONTROLTYPEID type{};element(client.get(),GetDlgItem(controls,id))->get_CurrentControlType(&type);require(type==UIA_TextControlTypeId,"Status is not text.");
                VARIANT live{};winrt::check_hresult(element(client.get(),GetDlgItem(controls,id))->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&live));require(live.vt==VT_I4 && live.lVal==Polite,"Status is not a polite live region.");}
            std::puts("{\"event\":\"native_toolbar_uia\",\"passed\":true}");return 0;
        }
        if(toggle){
            const auto parent=(toggle==1108 || toggle==1110 || toggle==1117 || toggle==1115 || toggle==1150)?root(pid,L"OkuReadSettings-v1"):controls;
            com_ptr<IUIAutomationTogglePattern> pattern;winrt::check_hresult(element(client.get(),GetDlgItem(parent,static_cast<int>(toggle)))->GetCurrentPatternAs(UIA_TogglePatternId,__uuidof(IUIAutomationTogglePattern),pattern.put_void()));
            require(static_cast<bool>(pattern),"Switch has no Toggle pattern.");winrt::check_hresult(pattern->Toggle());
            std::puts("{\"event\":\"native_toolbar_toggle\",\"passed\":true}");return 0;
        }
        if(settings_shortcuts){
            // UI council round 6: Settings lists every shortcut in one place, one stock
            // text line each, under a button that opens and closes the list. A shortcut
            // that Windows refused keeps its line and says so. Round 10: the rows follow
            // the tray menu, Read document's own keys have rows under them, the button's
            // help says when some are unavailable, the divider above the button is not
            // covered by a control, and a line has its place before it is shown.
            namespace keys=okuread::prototype;
            const auto popup=root(pid,L"OkuReadSettings-v1");
            const auto mask=static_cast<unsigned>(reinterpret_cast<UINT_PTR>(GetPropW(controls,L"OkuRead.App.ShortcutHints")));
            const auto button=GetDlgItem(popup,1113),note=GetDlgItem(popup,1114),document_note=GetDlgItem(popup,1129);
            require(button && note && document_note,"Settings has no keyboard shortcuts list.");
            // Note, one line per shortcut, note, one line per Read document key: reading order.
            std::vector<HWND> items{note};
            for(unsigned i=0;i<keys::shortcut_count;++i)items.push_back(GetDlgItem(popup,1120+static_cast<int>(i)));
            items.push_back(document_note);
            for(unsigned i=0;i<keys::document_keys.size();++i)items.push_back(GetDlgItem(popup,1130+static_cast<int>(i)));
            for(const auto item:items)require(item!=nullptr,"A keyboard shortcuts line is missing.");
            const auto value=element(client.get(),button);CONTROLTYPEID type{};BOOL focusable{};Text help;
            value->get_CurrentControlType(&type);value->get_CurrentIsKeyboardFocusable(&focusable);
            winrt::check_hresult(value->get_CurrentHelpText(&help.value));
            require(type==UIA_ButtonControlTypeId && focusable && help.str()==keys::shortcuts_help(mask) &&
                    msaa_description(button)==help.str(),"Keyboard shortcuts button role or help differs.");
            require((help.str().find(L"unavailable")!=std::wstring::npos)==(keys::refused_shortcuts(mask)!=0),"Keyboard shortcuts help misstates availability.");
            const auto press=[&]{
                com_ptr<IUIAutomationInvokePattern> action;
                winrt::check_hresult(value->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),action.put_void()));
                winrt::check_hresult(action->Invoke());
            };
            // The app hides the lines, renames the button, lays out and then shows the
            // lines, in another process: wait for the whole list, not its first line.
            const auto shown=[&](bool expected){
                const auto settled=[&]{
                    bool same=true;
                    for(const auto item:items)same=same && (IsWindowVisible(item)!=FALSE)==expected;
                    for(int id=1140;id<=1145;++id)same=same && (IsWindowVisible(GetDlgItem(popup,id))!=FALSE)==expected;
                    return same && name(value.get())==(expected?L"Hide keyboard shortcuts":L"Keyboard shortcuts");
                };
                for(unsigned attempt=0;attempt<400 && !settled();++attempt)Sleep(5);
                return settled();
            };
            // The divider above the button: painted by Settings itself, so it must lie in
            // a gap between the line under Start with Windows and the button.
            const auto divider_clear=[&]{
                const auto top=static_cast<int>(reinterpret_cast<UINT_PTR>(GetPropW(popup,L"OkuRead.Settings.ShortcutsRule")))-1;
                const auto thick=static_cast<int>(reinterpret_cast<UINT_PTR>(GetPropW(popup,L"OkuRead.Settings.RuleHeight")));
                if(top<0 || thick<1)return false;
                const int scrolled=(GetWindowLongPtrW(popup,GWL_STYLE)&WS_VSCROLL)?GetScrollPos(popup,SB_VERT):0;
                POINT origin{};ClientToScreen(popup,&origin);
                const RECT rule{origin.x,origin.y+top-scrolled,origin.x+1,origin.y+top-scrolled+thick};
                RECT above{},below{};GetWindowRect(GetDlgItem(popup,1111),&above);GetWindowRect(button,&below);
                if(rule.top<above.bottom || rule.bottom>below.top)return false;
                for(auto child=GetWindow(popup,GW_CHILD);child;child=GetWindow(child,GW_HWNDNEXT)){
                    RECT box{};if(!IsWindowVisible(child) || !GetWindowRect(child,&box))continue;
                    if(box.top<rule.bottom && box.bottom>rule.top)return false;
                }
                return true;
            };
            const bool was_open=IsWindowVisible(note)!=FALSE;
            if(!was_open){
                require(shown(false),"Closed shortcuts list shows lines or a wrong name.");
                require(divider_clear(),"The divider above Keyboard shortcuts is covered or missing.");
                press();
            }
            require(shown(true),"Keyboard shortcuts did not open.");
            require(name(element(client.get(),note).get())==keys::shortcut_note(mask),"Shortcuts note differs.");
            require(name(element(client.get(),document_note).get())==keys::document_keys_note,"Read document keys note differs.");
            HWND tab=button;
            const std::array<const wchar_t*,5> editor_labels{L"Action",L"Modifiers",L"Key",L"Apply shortcut",L"Reset all shortcuts"};
            for(int i=0;i<static_cast<int>(editor_labels.size());++i){
                const auto field=GetDlgItem(popup,1140+i);
                require(GetNextDlgTabItem(popup,tab,FALSE)==field,"Shortcut editor tab order differs.");
                tab=field;
                const auto control=element(client.get(),field);
                CONTROLTYPEID kind{};BOOL focus{};
                control->get_CurrentControlType(&kind);control->get_CurrentIsKeyboardFocusable(&focus);
                require(focus && kind==(i<3?UIA_ComboBoxControlTypeId:UIA_ButtonControlTypeId),"Shortcut editor role differs.");
                require(name(control.get())==editor_labels[i],"Shortcut editor label differs.");
            }
            const auto status=element(client.get(),GetDlgItem(popup,1145));
            VARIANT live{};winrt::check_hresult(status->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&live));
            require(live.vt==VT_I4 && live.lVal==Polite && !name(status.get()).empty(),"Shortcut status is not a polite live region.");
            VariantClear(&live);
            // Every line was placed before it was shown: no waiting here.
            RECT frame{},previous{};GetWindowRect(popup,&frame);GetWindowRect(button,&previous);
            for(std::size_t i=0;i<items.size();++i){
                const auto line=element(client.get(),items[i]);
                CONTROLTYPEID kind{};line->get_CurrentControlType(&kind);
                require(kind==UIA_TextControlTypeId,"A shortcut line is not stock text.");
                if(i>=1 && i<=keys::shortcut_count){
                    const auto row=static_cast<unsigned>(i-1);
                    require(name(line.get())==keys::shortcut_line(row,mask,expected_keys),"A shortcut line differs.");
                    require((name(line.get()).find(L", unavailable")!=std::wstring::npos)==!keys::shortcut_registered(mask,keys::shortcut_rows[row].id),"A shortcut line misstates availability.");
                }
                // Read document's keys are not registered with Windows: never "unavailable".
                if(i>keys::shortcut_count+1)
                    require(name(line.get())==keys::document_key_line(static_cast<unsigned>(i-keys::shortcut_count-2)),"A Read document key line differs.");
                RECT box{};GetWindowRect(items[i],&box);
                require(box.top>=previous.bottom && box.left>=frame.left && box.right<=frame.right && box.bottom>box.top,"Shortcut lines overlap, leave Settings, or were shown before they were placed.");
                previous=box;
            }
            require(divider_clear(),"The divider above Keyboard shortcuts is covered or missing with the list open.");
            if(!was_open){press();require(shown(false),"Keyboard shortcuts did not close.");}
            std::printf("{\"event\":\"native_settings_shortcuts\",\"passed\":true,\"lines\":%u,\"document_lines\":%zu,\"mask\":%u,\"unavailable\":%u}\n",
                        keys::shortcut_count,keys::document_keys.size(),mask,keys::refused_shortcuts(mask));return 0;
        }
        if(settings_option){
            // UI council round 7: an owner-requested Settings checkbox. Role, name, help,
            // the keyboard path to it, and what is announced when Space or Enter changes it.
            struct Option{unsigned id;int hint;const wchar_t* name;const wchar_t* help;const wchar_t* off;const wchar_t* on;bool advanced;};
            static constexpr wchar_t cover_help[]=
                L"Paints over the original letters with the colours around them, then draws OkuRead's text, so the original letters do not show beside it. Where letters cannot be told apart from a picture behind them, they stay. The text that screen readers get does not change.";
            // In high contrast (--forced-contrast) the cover option changes nothing, and its line says so.
            static constexpr Option contrast_cover{1115,1116,L"Cover original letters",cover_help,
                 L"Off. In Windows high contrast OkuRead's text already has its own background.",
                 L"On. No change in Windows high contrast: OkuRead's text already has its own background.",false};
            static constexpr Option options[]{
                {1115,1116,L"Cover original letters",cover_help,
                 L"Off. The original letters stay visible under OkuRead's text.",
                 L"On. The original letters are painted over with the colours around them.",false},
                // Decision 0027: Auto-hide controls, on by default.
                {1150,1151,L"Auto-hide controls",
                 L"Hides the controls a few seconds after a read while you are not using them. They stay while they have the keyboard or the pointer, while Settings is open, and while a read, Pause or a problem needs them. Show controls from the tray or its shortcut brings them back with the keyboard. Overlay text and Read document are not affected.",
                 L"Off. The controls stay visible while the overlay is open.",
                 L"On. The controls hide after a few seconds without use. Show controls brings them back.",false},
                {1117,1118,L"Include OkuRead text in screenshots",
                 L"Lets screenshots, recordings and screen sharing show the text OkuRead draws. Turns off when OkuRead quits. OkuRead saves no picture.",
                 L"Off. Screenshots and screen sharing leave out OkuRead's text and controls.",
                 L"On until OkuRead quits. Screenshots and screen sharing show OkuRead's text and controls.",false}};
            const Option* wanted{};for(const auto& option:options)if(option.id==settings_option)wanted=&option;
            require(wanted!=nullptr,"Unknown Settings option.");
            if(forced_contrast && wanted->id==contrast_cover.id)wanted=&contrast_cover;
            const auto popup=root(pid,L"OkuReadSettings-v1");
            const auto control=GetDlgItem(popup,static_cast<int>(wanted->id)),hint=GetDlgItem(popup,wanted->hint);
            require(control && hint,"Settings option is missing.");
            if(!IsWindowVisible(control)){
                require(wanted->advanced,"A main Settings option is hidden.");
                com_ptr<IUIAutomationInvokePattern> action;
                winrt::check_hresult(element(client.get(),GetDlgItem(popup,1109))->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),action.put_void()));
                winrt::check_hresult(action->Invoke());
            }
            // Advanced lays out before it shows its contents, one after the other, in
            // another process: wait for the option and for the line under it.
            for(unsigned attempt=0;attempt<400 && !(IsWindowVisible(control) && IsWindowVisible(hint));++attempt)Sleep(5);
            require(IsWindowVisible(control) && IsWindowVisible(hint),"Settings option stays hidden.");
            const auto option=element(client.get(),control);
            CONTROLTYPEID type{};BOOL focusable{};option->get_CurrentControlType(&type);option->get_CurrentIsKeyboardFocusable(&focusable);
            require(type==UIA_CheckBoxControlTypeId && focusable,"Settings option is not a keyboard accessible checkbox.");
            require(name(option.get())==wanted->name,"Settings option name differs.");
            Text help;winrt::check_hresult(option->get_CurrentHelpText(&help.value));
            require(help.str()==wanted->help && msaa_description(control)==help.str(),"Settings option help differs.");
            com_ptr<IUIAutomationTogglePattern> pattern;winrt::check_hresult(option->GetCurrentPatternAs(UIA_TogglePatternId,__uuidof(IUIAutomationTogglePattern),pattern.put_void()));
            require(static_cast<bool>(pattern),"Settings option has no Toggle pattern.");
            const auto checked=[&]{return SendMessageW(control,BM_GETCHECK,0,0)==BST_CHECKED;};
            const auto said=[&]{return name(element(client.get(),hint).get());};
            const bool initial=checked();
            ToggleState state{};winrt::check_hresult(pattern->get_CurrentToggleState(&state));
            require(state==(initial?ToggleState_On:ToggleState_Off),"Settings option toggle state differs.");
            require(said()==(initial?wanted->on:wanted->off),"Settings option line differs.");
            VARIANT live{};winrt::check_hresult(element(client.get(),hint)->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&live));
            const bool polite=live.vt==VT_I4 && live.lVal==1;VariantClear(&live);
            require(polite,"Settings option line is not a polite live region.");
            // Keyboard path: Tab reaches it, and it is inside the window when focused.
            bool reached{};HWND walk{};
            for(unsigned step=0;step<32 && !reached;++step){walk=GetNextDlgTabItem(popup,walk,FALSE);reached=walk==control;}
            require(reached,"Tab does not reach the Settings option.");
            winrt::check_hresult(option->SetFocus());
            // UI Automation sets focus through the owner's thread: wait for it to land,
            // retrying SetFocus if a concurrent desktop burst dropped the initial async request.
            GUITHREADINFO info{sizeof(info)};bool focused{};
            for(unsigned attempt=0;attempt<200 && !focused;++attempt){
                if(attempt && attempt%50==0)winrt::check_hresult(option->SetFocus());
                info={sizeof(info)};
                focused=GetGUIThreadInfo(GetWindowThreadProcessId(popup,nullptr),&info)!=FALSE && info.hwndFocus==control;
                if(!focused)Sleep(10);
            }
            require(focused,"Settings option did not receive keyboard focus.");
            for(unsigned attempt=0;attempt<100;++attempt){
                RECT area{},box{};GetWindowRect(popup,&area);GetWindowRect(control,&box);
                if(box.top>=area.top && box.bottom<=area.bottom)break;
                Sleep(5);
            }
            {RECT area{},box{};GetWindowRect(popup,&area);GetWindowRect(control,&box);
             require(box.top>=area.top && box.bottom<=area.bottom && box.left>=area.left && box.right<=area.right,"Focused Settings option is outside Settings.");}
            // What assistive technology is told: a state change on the checkbox and a
            // live-region change on its line, whose text is then the new state.
            struct Heard{HWND control{},hint{};unsigned states{},lines{};};
            static Heard heard;heard={control,hint};
            const auto hook=SetWinEventHook(EVENT_OBJECT_STATECHANGE,EVENT_OBJECT_LIVEREGIONCHANGED,nullptr,
                [](HWINEVENTHOOK,DWORD event,HWND window,LONG object,LONG child,DWORD,DWORD){
                    if(object!=OBJID_CLIENT || child!=CHILDID_SELF)return;
                    if(event==EVENT_OBJECT_STATECHANGE && window==heard.control)++heard.states;
                    if(event==EVENT_OBJECT_LIVEREGIONCHANGED && window==heard.hint)++heard.lines;
                },pid,0,WINEVENT_OUTOFCONTEXT);
            require(hook!=nullptr,"Accessibility event hook failed.");
            const auto pump=[]{MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}};
            bool expected=initial;unsigned changes{};
            for(const auto key:{VK_SPACE,VK_RETURN}){
                expected=!expected;const auto states=heard.states,lines=heard.lines;
                require(PostMessageW(control,WM_KEYDOWN,key,0)!=FALSE,"Settings option key routing failed.");
                PostMessageW(control,WM_KEYUP,key,0);
                bool changed{};
                for(unsigned attempt=0;attempt<600;++attempt){
                    pump();
                    if(checked()==expected && heard.states>states && heard.lines>lines){changed=true;break;}
                    Sleep(5);
                }
                if(!changed)UnhookWinEvent(hook);
                require(checked()==expected,"Settings option did not change with Space or Enter.");
                require(changed,"Settings option change was not announced.");
                require(said()==(expected?wanted->on:wanted->off),"Announced Settings option line differs.");
                winrt::check_hresult(pattern->get_CurrentToggleState(&state));
                require(state==(expected?ToggleState_On:ToggleState_Off),"Settings option toggle state did not follow.");
                // The line that was just announced is in view under its option, also
                // where Settings scrolls (large text, a small work area). When the two
                // are taller than the page, the option is at the top and the line starts
                // under it.
                bool in_view{};
                for(unsigned attempt=0;attempt<200 && !in_view;++attempt){
                    RECT area{},box{},line{};GetClientRect(popup,&area);MapWindowPoints(popup,nullptr,reinterpret_cast<POINT*>(&area),2);
                    GetWindowRect(control,&box);GetWindowRect(hint,&line);
                    in_view=box.top>=area.top && line.top>=box.bottom-2 && line.bottom>line.top && line.top<area.bottom &&
                            (line.bottom<=area.bottom || box.top<=area.top+1) && line.left>=area.left && line.right<=area.right;
                    if(!in_view)Sleep(5);
                }
                require(in_view,"The announced Settings option line is not in view under its option.");
                ++changes;
            }
            UnhookWinEvent(hook);
            require(checked()==initial,"Settings option keyboard test did not restore the state.");
            std::printf("{\"event\":\"native_settings_option\",\"passed\":true,\"id\":%u,\"keyboard_changes\":%u,\"state_events\":%u,\"live_region_events\":%u}\n",wanted->id,changes,heard.states,heard.lines);return 0;
        }
        if(settings_keys){
            const auto popup=root(pid,L"OkuReadSettings-v1");
            const auto control=GetDlgItem(popup,1108);
            const auto option=element(client.get(),control);
            winrt::check_hresult(option->SetFocus());
            GUITHREADINFO info{sizeof(info)};
            require(GetGUIThreadInfo(GetWindowThreadProcessId(popup,nullptr),&info)!=FALSE && info.hwndFocus==control,"Startup option did not receive native keyboard focus.");
            require(SendMessageW(control,BM_GETCHECK,0,0)==BST_UNCHECKED,"Startup keyboard test requires Off.");
            for(const auto key:{VK_RETURN,VK_SPACE})for(const auto expected:{BST_CHECKED,BST_UNCHECKED}){
                require(PostMessageW(control,WM_KEYDOWN,key,0)!=FALSE,"Startup key routing failed.");
                PostMessageW(control,WM_KEYUP,key,0);
                bool changed{};
                for(unsigned attempt=0;attempt<80;++attempt){if(SendMessageW(control,BM_GETCHECK,0,0)==expected){changed=true;break;}Sleep(5);}
                require(changed,"Startup option did not toggle with Enter or Space.");
            }
            std::puts("{\"event\":\"native_startup_keyboard\",\"passed\":true}");return 0;
        }
        if(settings_check){
            const auto popup=root(pid,L"OkuReadSettings-v1");
            const auto check_exit_order=[&]{
                const auto close=GetDlgItem(popup,1105),quit=GetDlgItem(popup,1008);
                RECT first{},second{};
                require(GetWindowRect(close,&first) && GetWindowRect(quit,&second),"Settings exit buttons are missing.");
                require(first.bottom<=second.top || (first.top==second.top && first.right<=second.left),
                        "Close settings must precede Quit OkuRead on screen.");
                require(GetNextDlgTabItem(popup,quit,TRUE)==close,"Reverse Tab from Quit must reach Close settings.");
            };
            check_exit_order();
            const auto read=GetDlgItem(popup,1006),advanced=GetDlgItem(popup,1109);
            const auto document_chord=okuread::prototype::shortcut_of(expected_keys,okuread::prototype::ShortcutAction::show_document).chord();
            const auto advanced_hint=GetDlgItem(popup,1112);
            require(read && advanced && GetDlgItem(popup,1011),"Advanced actions are missing from Settings.");
            if(!IsWindowVisible(read)){
                require(IsWindowVisible(GetDlgItem(popup,1117)) && IsWindowVisible(GetDlgItem(popup,1118)),"Screenshots option must be visible in top-level Settings.");
                require(!IsWindowVisible(GetDlgItem(popup,1152)) && !IsWindowVisible(GetDlgItem(popup,1157)),"OCR engine option must be hidden while Advanced is collapsed.");
                require(advanced_hint && IsWindowVisible(advanced_hint),"Collapsed Advanced hint is missing.");
                const auto hint=element(client.get(),advanced_hint);
                require(name(hint.get())==L"Read document ("+document_chord+L"), OCR engine, model memory","Advanced hint differs.");
                const auto advanced_value=element(client.get(),advanced);
                Text advanced_help;winrt::check_hresult(advanced_value->get_CurrentHelpText(&advanced_help.value));
                require(name(advanced_value.get())==L"Advanced" && advanced_help.str().find(document_chord)!=std::wstring::npos,
                    "Advanced button name or keyboard help differs.");
                HWND previous{};
                for(const auto id:{1101,1102,1115,1150,1117,1110,1108,1113,1109,1105,1008}){const auto next=GetNextDlgTabItem(popup,previous,FALSE);require(next==GetDlgItem(popup,id),"Collapsed Settings tab order differs.");previous=next;}
                com_ptr<IUIAutomationInvokePattern> action;
                winrt::check_hresult(element(client.get(),advanced)->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),action.put_void()));
                winrt::check_hresult(action->Invoke());
            }
            // Advanced hides its hint, lays out and then shows its contents in another process. Wait for all of it.
            const auto advanced_shown=[&]{return IsWindowVisible(read) && IsWindowVisible(GetDlgItem(popup,1011)) && IsWindowVisible(GetDlgItem(popup,1152)) && IsWindowVisible(GetDlgItem(popup,1157)) && IsWindowVisible(GetDlgItem(popup,1107)) && !IsWindowVisible(advanced_hint);};
            for(unsigned attempt=0;attempt<400 && !advanced_shown();++attempt)Sleep(5);
            require(IsWindowVisible(read) && IsWindowVisible(GetDlgItem(popup,1011)) && IsWindowVisible(GetDlgItem(popup,1152)) && IsWindowVisible(GetDlgItem(popup,1157)),"Advanced did not reveal Read, model state and OCR engine.");
            require(!IsWindowVisible(advanced_hint),"Collapsed hint is still visible after expanding.");
            const auto read_value=element(client.get(),read);Text accelerator,help;
            winrt::check_hresult(read_value->get_CurrentAcceleratorKey(&accelerator.value));
            winrt::check_hresult(read_value->get_CurrentHelpText(&help.value));
            // Said once: UIA has it in AcceleratorKey, MSAA at the start of the description.
            require(name(read_value.get())==L"Read document" && accelerator.str()==document_chord && !help.str().empty() &&
                    help.str().find(L"Ctrl+")==std::wstring::npos && help.str().find(L"napshot")==std::wstring::npos &&
                    msaa_description(read).starts_with(document_chord+L". "),"Advanced Read shortcut or help differs.");
            const std::array<std::pair<int,const wchar_t*>,4> combos{{{1101,L"Auto refresh interval"},{1102,L"Appearance"},{1103,L"Keep in GPU"},{1104,L"Keep in system RAM"}}};
            HWND previous{};
            check_exit_order();
            for(const auto id:{1101,1102,1115,1150,1117,1110,1108,1113,1109,1006,1152,1103,1104,1107,1105,1008}){const auto next=GetNextDlgTabItem(popup,previous,FALSE);require(next==GetDlgItem(popup,id),"Settings tab order differs.");previous=next;}
            require(GetNextDlgTabItem(popup,previous,FALSE)==GetDlgItem(popup,1101),"Settings tab order does not wrap.");
            for(const auto& [id,label]:combos){
                const auto value=element(client.get(),GetDlgItem(popup,id));CONTROLTYPEID type{};BOOL focusable{};value->get_CurrentControlType(&type);value->get_CurrentIsKeyboardFocusable(&focusable);
                require(type==UIA_ComboBoxControlTypeId && focusable,"Setting is not a stock combo.");require(name(value.get())==label,"Setting name differs.");
                com_ptr<IUIAutomationExpandCollapsePattern> expand;winrt::check_hresult(value->GetCurrentPatternAs(UIA_ExpandCollapsePatternId,__uuidof(IUIAutomationExpandCollapsePattern),expand.put_void()));require(static_cast<bool>(expand),"Setting cannot expand.");
                com_ptr<IUIAutomationValuePattern> values;winrt::check_hresult(value->GetCurrentPatternAs(UIA_ValuePatternId,__uuidof(IUIAutomationValuePattern),values.put_void()));require(static_cast<bool>(values),"Setting exposes no value.");
                Text text;winrt::check_hresult(values->get_CurrentValue(&text.value));require(!text.str().empty(),"Setting value is empty.");
                if(id==1101 && refresh_choice)require(text.str()==*refresh_choice,"Accessible refresh choice differs.");
            }
            const auto interval=GetDlgItem(popup,1101);
            for(const auto* choice:{L"As fast as possible",L"15 FPS",L"5 FPS",L"2 FPS"})
                require(SendMessageW(interval,CB_FINDSTRINGEXACT,static_cast<WPARAM>(-1),reinterpret_cast<LPARAM>(choice))!=CB_ERR,
                        "Faster refresh choice is missing.");
            for(const auto& [id,label]:std::array<std::pair<int,const wchar_t*>,2>{{{1008,L"Quit OkuRead"},{1105,L"Close settings"}}}){require(name(element(client.get(),GetDlgItem(popup,id)).get())==label,"Settings action name differs.");}
            const auto extra=element(client.get(),GetDlgItem(popup,1110));
            require(name(extra.get())==L"Use extra models for faster reading (uses more GPU memory)","Extra models option name differs.");
            CONTROLTYPEID extra_type{};BOOL extra_focusable{};extra->get_CurrentControlType(&extra_type);extra->get_CurrentIsKeyboardFocusable(&extra_focusable);
            require(extra_type==UIA_CheckBoxControlTypeId && extra_focusable,"Extra models option is not a keyboard accessible checkbox.");
            BSTR extra_help{};winrt::check_hresult(extra->get_CurrentHelpText(&extra_help));const std::wstring extra_description=extra_help?extra_help:L"";SysFreeString(extra_help);
            require(extra_description.find(L"next read")!=std::wstring::npos && extra_description.find(L"GPU memory")!=std::wstring::npos,"Extra models option description is missing.");
            com_ptr<IUIAutomationTogglePattern> extra_toggle;winrt::check_hresult(extra->GetCurrentPatternAs(UIA_TogglePatternId,__uuidof(IUIAutomationTogglePattern),extra_toggle.put_void()));
            ToggleState extra_state{};winrt::check_hresult(extra_toggle->get_CurrentToggleState(&extra_state));require(extra_state==(SendMessageW(GetDlgItem(popup,1110),BM_GETCHECK,0,0)==BST_CHECKED?ToggleState_On:ToggleState_Off),"Extra models checkbox state differs.");
            const auto startup=element(client.get(),GetDlgItem(popup,1108));
            require(name(startup.get())==L"Start with Windows","Startup option name differs.");
            Text startup_help;winrt::check_hresult(startup->get_CurrentHelpText(&startup_help.value));
            require(startup_help.str()==L"When on, OkuRead starts in the tray at sign-in. Models load on the first read." &&
                    msaa_description(GetDlgItem(popup,1108))==startup_help.str(),"Startup checkbox lacks sign-in guidance.");
            com_ptr<IUIAutomationTogglePattern> startup_toggle;winrt::check_hresult(startup->GetCurrentPatternAs(UIA_TogglePatternId,__uuidof(IUIAutomationTogglePattern),startup_toggle.put_void()));
            require(static_cast<bool>(startup_toggle),"Startup option has no Toggle pattern.");
            const auto startup_hint=element(client.get(),GetDlgItem(popup,1111));
            VARIANT live{};winrt::check_hresult(startup_hint->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&live));
            const bool polite=live.vt==VT_I4 && live.lVal==1;
            VariantClear(&live);
            require(polite,"Startup feedback is missing its polite live setting.");
            const auto engine_hwnd=GetDlgItem(popup,1152),engine_hint_hwnd=GetDlgItem(popup,1157);
            const auto engine=element(client.get(),engine_hwnd);
            for (int i=0;i<5;++i) {
                const auto radio=GetDlgItem(popup,1152+i);
                auto option=element(client.get(),radio);
                CONTROLTYPEID type{};BOOL enabled{};
                winrt::check_hresult(option->get_CurrentControlType(&type));
                winrt::check_hresult(option->get_CurrentIsEnabled(&enabled));
                require(type==UIA_RadioButtonControlTypeId && !name(option.get()).empty() &&
                        !!enabled==!!IsWindowEnabled(radio),"OCR radio button accessibility differs.");
            }
            Text engine_help;winrt::check_hresult(engine->get_CurrentHelpText(&engine_help.value));
            require(engine_help.str().find(L"RAM")!=std::wstring::npos && engine_help.str().find(L"disk")!=std::wstring::npos &&
                    engine_help.str().find(L"next read")!=std::wstring::npos && msaa_description(engine_hwnd)==engine_help.str(),
                    "OCR engine option help differs.");
            const auto engine_hint=element(client.get(),engine_hint_hwnd);
            VARIANT engine_live{};winrt::check_hresult(engine_hint->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&engine_live));
            const bool engine_polite=engine_live.vt==VT_I4 && engine_live.lVal==1;
            VariantClear(&engine_live);
            require(engine_polite && !name(engine_hint.get()).empty(),"OCR engine status is missing its polite live setting.");
            rects_sound(popup,{1101,1102,1115,1116,1150,1151,1117,1118,1110,1108,1111,1152,1153,1154,1155,1156,1157,1103,1104,1106,1008,1105},true);
            RECT frame{};GetWindowRect(popup,&frame);for(const auto id:{1101,1104,1008,1105}){RECT box{};GetWindowRect(GetDlgItem(popup,id),&box);if(!(GetWindowLongPtrW(popup,GWL_STYLE)&WS_VSCROLL))require(box.top>=frame.top && box.left>=frame.left && box.right<=frame.right,"Settings control is clipped.");}
            std::puts("{\"event\":\"native_settings_uia\",\"passed\":true}");return 0;
        }
        if(invoke){
            auto target=doc_pid?root(doc_pid,L"OkuReadNativeDocument-v1"):controls;
            const auto invoke_child=[&](HWND parent,int id){com_ptr<IUIAutomationInvokePattern> action;winrt::check_hresult(element(client.get(),GetDlgItem(parent,id))->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),action.put_void()));require(static_cast<bool>(action),"Action has no Invoke pattern.");winrt::check_hresult(action->Invoke());};
            if(!doc_pid && invoke==1006){
                if(!GetPropW(controls,L"OkuRead.App.SettingsOpen"))invoke_child(controls,1007);
                for(unsigned attempt=0;attempt<80 && !GetPropW(controls,L"OkuRead.App.SettingsOpen");++attempt)Sleep(5);
                target=root(pid,L"OkuReadSettings-v1");
                if(!IsWindowVisible(GetDlgItem(target,1006)))invoke_child(target,1109);
                for(unsigned attempt=0;attempt<400 && !IsWindowVisible(GetDlgItem(target,1006));++attempt)Sleep(5);
                require(IsWindowVisible(GetDlgItem(target,1006)),"Read remains hidden in Advanced.");
            }
            invoke_child(target,static_cast<int>(invoke));std::puts("{\"event\":\"native_app_invoke\",\"passed\":true}");return 0;
        }
        if(main_only){const auto pixels=ink(GetDlgItem(controls,1004));require(pixels>8,"Application status painted blank.");std::printf("{\"event\":\"native_app_controls\",\"passed\":true,\"ink_pixels\":%u}\n",pixels);return 0;}
        auto expected=okuread::native_app::native_snapshot(input());if(wrong){require(expected.document.has_value(),"Expected document missing.");expected.document->append(L" absent negative control");if(!expected.source.lines.empty())expected.source.lines.front().words.front().text.append(L" absent");}
        if(doc_pid){
            const auto window=root(doc_pid,L"OkuReadNativeDocument-v1"),edit=GetDlgItem(window,1001);require(edit!=nullptr,"Reading child missing.");
            inspect_icons(window);
            RECT area{};GetClientRect(window,&area);MapWindowPoints(window,nullptr,reinterpret_cast<POINT*>(&area),2);
            for(const auto id:{1001,1005,1002}){RECT child{};GetWindowRect(GetDlgItem(window,id),&child);require(child.left>=area.left && child.top>=area.top && child.right<=area.right && child.bottom<=area.bottom && child.right>child.left && child.bottom>child.top,"Reading action clipped.");}
            const auto value=element(client.get(),edit);CONTROLTYPEID type{};UIA_HWND native{};BOOL focusable{};value->get_CurrentControlType(&type);value->get_CurrentNativeWindowHandle(&native);value->get_CurrentIsKeyboardFocusable(&focusable);
            require(type==UIA_DocumentControlTypeId && native && focusable,"Reading document contract missing.");
            // One vocabulary: the strip's names, and no "snapshot" or "OCR" in what is spoken.
            require(name(value.get())==L"Text read from the screen","Reading text name differs.");
            if(GetPropW(window,L"OkuRead.Document.Stale")){
                const auto summary=name(element(client.get(),GetDlgItem(window,1007)).get());
                require(msaa_description(edit)==summary.substr(0,summary.find_first_of(L"\r\n")),"Earlier text description differs from its status.");
            }
            for(const auto& [id,label]:std::array<std::pair<int,const wchar_t*>,4>{{{1003,L"Smaller text"},{1004,L"Larger text"},{1005,L"Refresh"},{1002,L"Close overlay"}}})
                require(name(element(client.get(),GetDlgItem(window,id)).get())==label,"Reading action name differs.");
            com_ptr<IUIAutomationTextPattern> pattern;winrt::check_hresult(value->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),pattern.put_void()));
            com_ptr<IUIAutomationTextRange> range;winrt::check_hresult(pattern->get_DocumentRange(range.put()));Text text;winrt::check_hresult(range->GetText(-1,&text.value));
            auto actual=normalized(text.str()),wanted=normalized(*expected.document);
            if(actual.size()==wanted.size()+1 && actual.back()==L'\n')actual.pop_back();
            require(actual==wanted,"Full reading document differs.");
            com_ptr<IUIAutomationValuePattern> values;winrt::check_hresult(value->GetCurrentPatternAs(UIA_ValuePatternId,__uuidof(IUIAutomationValuePattern),values.put_void()));Text value_text;winrt::check_hresult(values->get_CurrentValue(&value_text.value));require(normalized(value_text.str())==wanted,"Reading Value differs.");
            com_ptr<IUIAutomationTextRange> word;winrt::check_hresult(range->Clone(word.put()));word->MoveEndpointByRange(TextPatternRangeEndpoint_End,word.get(),TextPatternRangeEndpoint_Start);word->ExpandToEnclosingUnit(TextUnit_Word);winrt::check_hresult(word->Select());
            com_ptr<IUIAutomationTextRangeArray> selection;winrt::check_hresult(pattern->GetSelection(selection.put()));int count{};selection->get_Length(&count);require(count==1,"Reading selection missing.");com_ptr<IUIAutomationTextRange> selected;selection->GetElement(0,selected.put());BOOL same{};selected->Compare(word.get(),&same);require(same!=FALSE,"Reading selection did not round-trip.");
            if(document_size){
                RECT frame{};GetWindowRect(window,&frame);
                const auto narrow=MulDiv(490,static_cast<int>(GetDpiForWindow(window)),96);
                require(SetWindowPos(window,nullptr,0,0,std::min<LONG>(narrow,frame.right-frame.left),frame.bottom-frame.top,
                                     SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"Reading window could not narrow.");
                GetClientRect(window,&area);MapWindowPoints(window,nullptr,reinterpret_cast<POINT*>(&area),2);
                rects_sound(window,{1001,1003,1004,1006,1005,1002},false);
                for(const auto id:{1001,1003,1004,1006,1005,1002}){
                    const auto child=GetDlgItem(window,id);
                    RECT box{};GetWindowRect(child,&box);
                    require(box.left>=area.left && box.top>=area.top && box.right<=area.right &&
                            box.bottom<=area.bottom,"Reading size action clipped.");
                }
                HWND previous{};
                for(const auto id:{1001,1003,1004,1005,1002}){
                    const auto child=GetDlgItem(window,id);
                    require(GetNextDlgTabItem(window,previous,FALSE)==child,"Reading tab order differs.");
                    previous=child;
                }
                const auto status=element(client.get(),GetDlgItem(window,1006));
                VARIANT live{};winrt::check_hresult(status->GetCurrentPropertyValue(UIA_LiveSettingPropertyId,&live));
                const bool polite=live.vt==VT_I4 && live.lVal==1;VariantClear(&live);
                require(polite,"Text size is missing its polite live setting.");
                const auto size=[&](){
                    VARIANT attribute{};winrt::check_hresult(word->GetAttributeValue(UIA_FontSizeAttributeId,&attribute));
                    const auto result=attribute.vt==VT_R8?attribute.dblVal:0.0;
                    VariantClear(&attribute);return result;
                };
                const auto initial=size();
                require(initial>=12 && initial<=70,"Expected a size below the upper limit.");
                const auto check_size=[&](int expected_points){
                    const auto expected_name=L"Text size "+std::to_wstring(expected_points)+L" points";
                    for(auto attempt=0;attempt<40 && name(status.get())!=expected_name;++attempt)Sleep(10);
                    require(name(status.get())==expected_name && size()==expected_points,"Font size and visible status disagree.");
                    com_ptr<IUIAutomationTextRangeArray> after;winrt::check_hresult(pattern->GetSelection(after.put()));
                    com_ptr<IUIAutomationTextRange> current;winrt::check_hresult(after->GetElement(0,current.put()));
                    BOOL unchanged{};winrt::check_hresult(current->Compare(selected.get(),&unchanged));
                    require(unchanged!=FALSE,"Resizing lost the reading selection.");
                    Text held;winrt::check_hresult(range->GetText(-1,&held.value));
                    require(normalized(held.str())==wanted,"Resizing invalidated the held document range.");
                };
                const auto change=[&](int id,const wchar_t* label,int expected_points){
                    const auto button=element(client.get(),GetDlgItem(window,id));
                    CONTROLTYPEID kind{};BOOL keyboard{};button->get_CurrentControlType(&kind);button->get_CurrentIsKeyboardFocusable(&keyboard);
                    require(kind==UIA_ButtonControlTypeId && keyboard && name(button.get())==label,"Reading size button is missing.");
                    com_ptr<IUIAutomationInvokePattern> action;
                    winrt::check_hresult(button->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),action.put_void()));
                    require(static_cast<bool>(action),"Reading size has no Invoke pattern.");winrt::check_hresult(action->Invoke());
                    check_size(expected_points);
                };
                const auto reads=GetPropW(controls,L"OkuRead.App.ReadStarts");
                change(1004,L"Larger text",static_cast<int>(initial)+2);
                SendMessageW(controls,WM_APP+150,2109,0); // Tray Advanced: Smaller reading text.
                check_size(static_cast<int>(initial));
                SendMessageW(controls,WM_APP+150,2108,0); // Tray Advanced: Larger reading text.
                check_size(static_cast<int>(initial)+2);
                change(1003,L"Smaller text",static_cast<int>(initial));
                require(GetPropW(controls,L"OkuRead.App.ReadStarts")==reads,"Resizing started a screen read.");
            }
            if(document_narrow){
                // Read document at a large text scale in a narrow window (decision 0008:
                // controls keep the requested text scale), with screenshot testing on.
                const auto dpi=static_cast<int>(GetDpiForWindow(window));
                const auto at=[&](int value){return MulDiv(value,dpi,96);};
                const auto child_rect=[&](int id){RECT box{};GetWindowRect(GetDlgItem(window,id),&box);return box;};
                const auto client_rect=[&](){RECT box{};GetClientRect(window,&box);MapWindowPoints(window,nullptr,reinterpret_cast<POINT*>(&box),2);return box;};
                // The client area says that screenshot testing is on (the title is cut when narrow).
                const auto badge=GetDlgItem(window,1009);
                require(badge && IsWindowVisible(badge),"Screenshot testing badge missing.");
                require(name(element(client.get(),badge).get())==L"Screenshot testing on","Screenshot testing badge wording differs.");
                MONITORINFO monitor{sizeof(monitor)};require(GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor)!=FALSE,"Reading monitor missing.");
                const auto tall=std::min<LONG>(at(680),monitor.rcWork.bottom-monitor.rcWork.top);
                const auto reading_points=static_cast<int>(reinterpret_cast<UINT_PTR>(GetPropW(window,L"OkuRead.Test.Points")));
                // Ask for a narrower window than the controls can use; the window keeps a
                // width at which every label still fits.
                require(SetWindowPos(window,nullptr,0,0,at(260),tall,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"Reading window could not narrow.");
                RECT frame{};GetWindowRect(window,&frame);
                const auto requested=static_cast<int>(reinterpret_cast<UINT_PTR>(GetPropW(window,L"OkuRead.Test.ControlFontRequested")));
                const auto applied=static_cast<int>(reinterpret_cast<UINT_PTR>(GetPropW(window,L"OkuRead.Test.ControlFont")));
                const auto expected_font=static_cast<int>(std::lround(MulDiv(11,dpi,72)*2.25));
                require(requested>=expected_font-1 && requested<=expected_font+1,"Document controls ignore the text scale.");
                require(applied==requested,"Document controls shrank below the requested text scale.");
                const auto check_layout=[&](){
                    const auto area=client_rect();
                    // The summary line may give way to the text when there is no room (the title keeps it).
                    std::vector<int> shown{1009,1001,1006,1003,1004,1005,1002};
                    if(IsWindowVisible(GetDlgItem(window,1007)))shown.insert(shown.begin(),1007);
                    rects_sound(window,shown,false);
                    for(const auto id:shown){
                        const auto box=child_rect(id);
                        require(box.left>=area.left && box.top>=area.top && box.right<=area.right && box.bottom<=area.bottom,"Reading control clipped when narrow.");
                    }
                    // The reading pane keeps a floor: a third of the client height, and room
                    // for two lines at the reading size the document opened with.
                    const auto pane=child_rect(1001);const auto pane_height=pane.bottom-pane.top;
                    require(pane_height*3>=area.bottom-area.top,"Reading pane lost its share of the window.");
                    require(pane_height>=2*MulDiv(reading_points,dpi,72),"Reading pane shows fewer than two lines.");
                    // Every visible label word fits its button at the requested size.
                    const auto font=CreateFontW(-applied,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,DEFAULT_QUALITY,DEFAULT_PITCH,L"Segoe UI");
                    require(font!=nullptr,"Probe font failed.");
                    const auto dc=GetDC(window);const auto old=SelectObject(dc,font);
                    for(const auto& [id,label]:{std::pair{1003,std::wstring(L"Smaller")},std::pair{1004,std::wstring(L"Larger")},
                                                std::pair{1005,std::wstring(L"Refresh")},std::pair{1002,std::wstring(L"Close overlay")}}){
                        // The same insets as the compact button paint: 10 px a side, and the icon when shown.
                        SIZE glyph{};GetTextExtentPoint32W(dc,L"M",1,&glyph);
                        const auto icon=GetPropW(GetDlgItem(window,id),L"OkuRead.Icon")?glyph.cy+at(6):0;
                        const auto box=child_rect(id);const auto inner=box.right-box.left-2*at(10)-icon;
                        for(const auto word:{label.substr(0,label.find(L' ')),label.find(L' ')==std::wstring::npos?std::wstring{}:label.substr(label.find(L' ')+1)}){
                            if(word.empty())continue;
                            SIZE extent{};GetTextExtentPoint32W(dc,word.c_str(),static_cast<int>(word.size()),&extent);
                            require(extent.cx<=inner,"A document button label is cut when narrow.");
                        }
                        RECT wrapped{0,0,inner,0};DrawTextW(dc,label.c_str(),-1,&wrapped,DT_CALCRECT|DT_WORDBREAK);
                        require(wrapped.bottom+at(10)<=box.bottom-box.top,"A document button label is cut off at the bottom.");
                    }
                    SelectObject(dc,old);ReleaseDC(window,dc);DeleteObject(font);
                };
                check_layout();
                // Size limits are said, the buttons stay enabled, and pressing again repeats the limit.
                const auto status=element(client.get(),GetDlgItem(window,1006));
                // UIA Invoke is slow on the private desktop, so the steps between the limits
                // use the button's own command; every press at a limit goes through UIA.
                const auto press=[&](int id,const std::wstring& expected,bool automation=true){
                    if(automation){
                        const auto button=element(client.get(),GetDlgItem(window,id));
                        com_ptr<IUIAutomationInvokePattern> action;
                        winrt::check_hresult(button->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),action.put_void()));
                        require(static_cast<bool>(action),"Reading size has no Invoke pattern.");winrt::check_hresult(action->Invoke());
                    }else SendMessageW(window,WM_COMMAND,MAKEWPARAM(id,BN_CLICKED),reinterpret_cast<LPARAM>(GetDlgItem(window,id)));
                    for(auto attempt=0;attempt<40 && name(status.get())!=expected;++attempt)Sleep(10);
                    require(name(status.get())==expected,"Text size status differs.");
                    require(IsWindowEnabled(GetDlgItem(window,id))!=FALSE,"A size button was disabled at its limit.");
                };
                const auto reads=GetPropW(controls,L"OkuRead.App.ReadStarts");
                for(auto points=reading_points-2;points>12;points-=2)
                    press(1003,L"Text size "+std::to_wstring(points)+L" points",false);
                press(1003,L"Text size 12 points, smallest");
                press(1003,L"Text size 12 points, smallest");
                check_layout();
                for(auto points=14;points<72;points+=2)press(1004,L"Text size "+std::to_wstring(points)+L" points",false);
                press(1004,L"Text size 72 points, largest");
                press(1004,L"Text size 72 points, largest");
                check_layout();
                require(GetPropW(controls,L"OkuRead.App.ReadStarts")==reads,"Resizing started a screen read.");
            }
            int moved{};word->Move(TextUnit_Line,1,&moved);require(moved==1,"Reading cannot move to the next line.");
            const auto pixels=ink(edit);require(pixels>8,"Reading document painted blank.");
            if(hold_range){SetPropW(window,L"OkuRead.Probe.RangeHeld",reinterpret_cast<HANDLE>(1));const auto end=GetTickCount64()+8000;while(IsWindow(window) && GetTickCount64()<end)Sleep(10);Text retired;const auto hr=range->GetText(-1,&retired.value);require(FAILED(hr),"Retired reading range still succeeds.");}
            if(hold_live_range){
                SetPropW(window,L"OkuRead.Probe.RangeHeld",reinterpret_cast<HANDLE>(1));const auto end=GetTickCount64()+10000;
                while(IsWindow(window) && !GetPropW(window,L"OkuRead.Probe.RangeCheck") && GetTickCount64()<end)Sleep(10);
                require(IsWindow(window) && GetPropW(window,L"OkuRead.Probe.RangeCheck"),"Held reading window was replaced during refocus.");
                Text retained;winrt::check_hresult(range->GetText(-1,&retained.value));require(normalized(retained.str())==wanted,"Refocus invalidated a held reading range.");
            }
            std::printf("{\"event\":\"native_app_document\",\"passed\":true,\"characters\":%zu,\"ink_pixels\":%u,\"selection\":true,\"line_move\":true,\"cached_range_retired\":%s}\n",wanted.size(),pixels,hold_range?"true":"false");return 0;
        }
        const auto blocks=okuread::reading_fixture::reading_blocks(expected.source);unsigned points{};RECT strip{};if(!GetPropW(controls,L"OkuRead.App.ControlsMinimized"))GetWindowRect(controls,&strip);POINT uncovered{};const okuread::reading_fixture::ReadingBlock* chosen{};
        struct RestoreControlPosition {
            HWND window{};RECT original{};bool moved{};
            ~RestoreControlPosition(){if(moved && IsWindow(window))SetWindowPos(window,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);}
        } restore_controls{controls,strip,false};
        const auto uncovered_count=[&](const RECT& rectangle){
            unsigned count{};
            for(const auto& line:expected.source.lines)for(const auto& word:line.words){
                const POINT point{word.box.x+word.box.width/2,word.box.y+word.box.height/2};
                if(!PtInRect(&rectangle,point))++count;
            }
            return count;
        };
        // A deliberately narrow, large-text strip can cover the entire small
        // generated fixture. Move only our controls on this isolated desktop;
        // keep every reading target at its original source coordinate.
        if(!uncovered_count(strip)){
            MONITORINFO monitor{sizeof(monitor)};
            require(GetMonitorInfoW(MonitorFromWindow(controls,MONITOR_DEFAULTTONEAREST),&monitor)!=FALSE,"Reading oracle work area missing.");
            const auto& work=monitor.rcWork;const auto width=strip.right-strip.left,height=strip.bottom-strip.top;
            RECT best=strip;unsigned most{};
            for(const auto x:{work.left,work.right-width})for(const auto y:{work.top,work.bottom-height}){
                const RECT candidate{x,y,x+width,y+height};const auto count=uncovered_count(candidate);
                if(count>most){best=candidate;most=count;}
            }
            require(most>0,"No room to uncover a generated reading target.");
            require(SetWindowPos(controls,nullptr,best.left,best.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"Control move for reading oracle failed.");
            restore_controls.moved=true;GetWindowRect(controls,&strip);
        }
        if(horizontal){
            // Independent literal order, rather than accepting whatever the
            // grouping implementation happened to produce for the fixture.
            const std::array<std::wstring_view,3> names{L"First continues right\nNextLine",L"Other\nColumn",L"Separate paragraph"};
            require(blocks.size()==names.size(),"Horizontal fixture paragraph count differs.");
            for(std::size_t i=0;i<names.size();++i)require(blocks[i].text==names[i],"Same-row continuation or paragraph separation differs.");
        }
        if(reading_caption){
            // Independent owner-supplied caption, not a self-comparison of
            // the grouping algorithm. Punctuation is ignored only here;
            // every actual UIA Name is still compared literally below.
            const auto canonical=[](std::wstring_view value){
                std::wstring text;bool space{};
                for(const auto ch:value){
                    if(ch==L' ' || ch==L'\n' || ch==L'\r' || ch==L'\t'){space=!text.empty();continue;}
                    if((ch>=L'A' && ch<=L'Z') || (ch>=L'a' && ch<=L'z')){
                        if(space)text+=L' ';space=false;text+=ch>=L'A' && ch<=L'Z'?static_cast<wchar_t>(ch-L'A'+L'a'):ch;
                    }
                }
                return text;
            };
            unsigned captions{};
            for(const auto& block:blocks)if(canonical(block.text).starts_with(L"realizing")){
                require(canonical(block.text)==L"realizing the computer asks are you a robot cuz maybe hes searching for his family",
                    "Caption has a missing, interleaved or duplicated word.");
                require(std::count(block.text.begin(),block.text.end(),L'\n')==3,"Caption visual rows were not retained.");++captions;
            }
            require(captions==1,"Caption is fragmented into separate reading targets.");
        }
        // Round 9: a silent second recognition (the last block.silent lines) is
        // checked like every word: pointing at it gives its whole phrase. Count
        // those points, and how often the silent word's own letters still occur
        // in that Name through the word whose ink it repeats (numbers only).
        unsigned silent_points{},silent_text_in_name{};
        for(const auto& block:blocks)for(std::size_t position=0;position<block.lines.size();++position)for(const auto& word:expected.source.lines[block.lines[position]].words){
            POINT point{word.box.x+word.box.width/2,word.box.y+word.box.height/2};if(PtInRect(&strip,point))continue;
            com_ptr<IUIAutomationElement> at;winrt::check_hresult(client->ElementFromPoint(point,at.put()));int owner{};at->get_CurrentProcessId(&owner);
            require(owner==static_cast<int>(pid) && name(at.get())==block.text,"Global reading target differs.");++points;
            if(position+block.silent>=block.lines.size()){
                ++silent_points;
                std::wstring folded_name,folded_word;
                for(const auto c:block.text)if(std::iswalnum(c))folded_name+=static_cast<wchar_t>(std::towlower(c));
                for(const auto c:word.text)if(std::iswalnum(c))folded_word+=static_cast<wchar_t>(std::towlower(c));
                silent_text_in_name+=!folded_word.empty() && folded_name.find(folded_word)!=std::wstring::npos;
            }
            if(reading_caption){
                com_ptr<IUIAutomationLegacyIAccessiblePattern> legacy;
                winrt::check_hresult(at->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,__uuidof(IUIAutomationLegacyIAccessiblePattern),legacy.put_void()));
                Text text;winrt::check_hresult(legacy->get_CurrentName(&text.value));
                require(text.str()==block.text,"Legacy reading target differs from the complete paragraph.");
            }
            if(!chosen){uncovered=point;chosen=&block;}
        }
        if(hold_retired || hold_retained){
            // A screen reader can keep an element across a generation. Retired
            // text must stay unavailable however the element is re-read.
            require(chosen!=nullptr,"No uncovered word for the held-element oracle.");
            com_ptr<IUIAutomationElement> held;winrt::check_hresult(client->ElementFromPoint(uncovered,held.put()));require(name(held.get())==chosen->text,"Held overlay element differs before retirement.");
            SetPropW(controls,L"OkuRead.Probe.OverlayHeld",reinterpret_cast<HANDLE>(1));
            const auto end=GetTickCount64()+20000;while(!GetPropW(controls,L"OkuRead.Probe.Check") && GetTickCount64()<end)Sleep(5);require(GetPropW(controls,L"OkuRead.Probe.Check")!=nullptr,"Held-element check was not requested.");
            Text current;const auto hr=held->get_CurrentName(&current.value);
            com_ptr<IUIAutomationCacheRequest> request;winrt::check_hresult(client->CreateCacheRequest(request.put()));winrt::check_hresult(request->AddProperty(UIA_NamePropertyId));
            com_ptr<IUIAutomationElement> updated;const auto refreshed=held->BuildUpdatedCache(request.get(),updated.put());Text cached;if(SUCCEEDED(refreshed) && updated)(void)updated->get_CachedName(&cached.value);
            com_ptr<IUIAutomationLegacyIAccessiblePattern> legacy;const auto legacy_hr=held->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,__uuidof(IUIAutomationLegacyIAccessiblePattern),legacy.put_void());Text legacy_name;if(SUCCEEDED(legacy_hr) && legacy)(void)legacy->get_CurrentName(&legacy_name.value);
            if(hold_retained)require(SUCCEEDED(hr) && current.str()==chosen->text && legacy_name.str()==chosen->text,"Retained overlay element lost its text.");
            else{
                require((FAILED(hr) || current.str().empty()) && cached.str().empty() && legacy_name.str().empty(),"Retired overlay element still exposes text.");
                com_ptr<IUIAutomationElement> hit;if(SUCCEEDED(client->ElementFromPoint(uncovered,hit.put())) && hit){BOOL same{};const auto compared=client->CompareElements(hit.get(),held.get(),&same);require(FAILED(compared) || same==FALSE,"A retired overlay element was reused.");}
            }
            std::printf("{\"event\":\"native_overlay_held_element\",\"passed\":true,\"mode\":\"%s\",\"current_hresult\":%u,\"cache_hresult\":%u,\"legacy_hresult\":%u}\n",hold_retained?"retained":"retired",static_cast<unsigned>(hr),static_cast<unsigned>(refreshed),static_cast<unsigned>(legacy_hr));return 0;
        }
        if(move_controls){
            require(chosen!=nullptr,"No uncovered word for the control-clip oracle.");
            const auto target=root(pid,L"OkuReadSourceReadingBlock-v1");
            const auto updates=[&](const wchar_t* key){return reinterpret_cast<UINT_PTR>(GetPropW(target,key));};
            const auto initial_mode=updates(L"OkuRead.Latency.ModeUpdates");require(initial_mode==1,"Initial reading mode was applied redundantly.");
            const auto checkbox=GetDlgItem(controls,1003);
            for(unsigned i=0;i<3;++i){SendMessageW(checkbox,BM_SETCHECK,BST_CHECKED,0);SendMessageW(controls,WM_COMMAND,1003,reinterpret_cast<LPARAM>(checkbox));}
            require(updates(L"OkuRead.Latency.ModeUpdates")==initial_mode,"Unchanged reading mode rewrote native alpha.");
            for(const auto mode:{BST_UNCHECKED,BST_CHECKED}){SendMessageW(checkbox,BM_SETCHECK,mode,0);SendMessageW(controls,WM_COMMAND,1003,reinterpret_cast<LPARAM>(checkbox));}
            require(updates(L"OkuRead.Latency.ModeUpdates")==initial_mode+2,"A changed reading mode was not applied.");
            BYTE alpha{};DWORD flags{};require(GetLayeredWindowAttributes(target,nullptr,&alpha,&flags) && alpha==0 && (flags&LWA_ALPHA),"Pass-through alpha did not return after toggling.");
            // The mode-change announcement may reflow and clamp the strip.
            // Move from its current origin, rather than a pre-toggle rectangle.
            require(GetWindowRect(controls,&strip)!=FALSE,"Current control geometry missing.");
            RECT close{};require(GetWindowRect(GetDlgItem(controls,1002),&close)!=FALSE,"Close button geometry missing.");
            // Status reflow keeps the real strip inside its work area. The
            // original first word may require a negative/off-screen origin to
            // put Close over it; choose a word with a valid on-screen move.
            MONITORINFO clip_monitor{sizeof(clip_monitor)};
            require(GetMonitorInfoW(MonitorFromWindow(controls,MONITOR_DEFAULTTONEAREST),&clip_monitor)!=FALSE,"Control move work area missing.");
            const POINT close_offset{(close.left+close.right)/2-strip.left,(close.top+close.bottom)/2-strip.top};
            bool move_target{};
            for(const auto& block:blocks){
                for(const auto index:block.lines){
                    for(const auto& word:expected.source.lines[index].words){
                        const POINT point{word.box.x+word.box.width/2,word.box.y+word.box.height/2};
                        const RECT moved{point.x-close_offset.x,point.y-close_offset.y,
                            point.x-close_offset.x+strip.right-strip.left,point.y-close_offset.y+strip.bottom-strip.top};
                        const auto& work=clip_monitor.rcWork;
                        if(!PtInRect(&strip,point) && moved.left>=work.left && moved.top>=work.top && moved.right<=work.right && moved.bottom<=work.bottom){uncovered=point;chosen=&block;move_target=true;break;}
                    }
                    if(move_target)break;
                }
                if(move_target)break;
            }
            require(move_target,"No on-screen reading point permits the Close-button overlap check.");
            const auto first_clip=updates(L"OkuRead.Latency.ClipUpdates");
            for(unsigned i=0;i<3;++i)require(SetWindowPos(controls,nullptr,strip.left,strip.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"Repeated control placement failed.");
            require(updates(L"OkuRead.Latency.ClipUpdates")==first_clip,"Unchanged control geometry rewrote a word region.");
            require(SetWindowPos(controls,nullptr,strip.left+uncovered.x-(close.left+close.right)/2,
                strip.top+uncovered.y-(close.top+close.bottom)/2,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"Control move over a word failed.");
            require(GetAncestor(WindowFromPoint(uncovered),GA_ROOT)==controls,"A word intercepted the moved Close button.");
            com_ptr<IUIAutomationElement> hit;winrt::check_hresult(client->ElementFromPoint(uncovered,hit.put()));BOOL same{};
            winrt::check_hresult(client->CompareElements(hit.get(),element(client.get(),GetDlgItem(controls,1002)).get(),&same));
            if(!same){
                RECT moved_close{},hit_bounds{},moved_strip{};CONTROLTYPEID role{};
                GetWindowRect(GetDlgItem(controls,1002),&moved_close);GetWindowRect(controls,&moved_strip);
                (void)hit->get_CurrentBoundingRectangle(&hit_bounds);(void)hit->get_CurrentControlType(&role);
                std::printf("{\"event\":\"native_publication_hit\",\"passed\":false,\"point_x\":%ld,\"point_y\":%ld,\"close_left\":%ld,\"close_top\":%ld,\"close_right\":%ld,\"close_bottom\":%ld,\"strip_left\":%ld,\"strip_top\":%ld,\"hit_left\":%ld,\"hit_top\":%ld,\"hit_right\":%ld,\"hit_bottom\":%ld,\"hit_role\":%d,\"win32_id\":%d}\n",
                    uncovered.x,uncovered.y,moved_close.left,moved_close.top,moved_close.right,moved_close.bottom,moved_strip.left,moved_strip.top,hit_bounds.left,hit_bounds.top,hit_bounds.right,hit_bounds.bottom,role,GetDlgCtrlID(WindowFromPoint(uncovered)));
            }
            require(same!=FALSE,"A word intercepted Close in UIA discovery.");
            require(SetWindowPos(controls,nullptr,strip.left,strip.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"Control restoration failed.");
            winrt::check_hresult(client->ElementFromPoint(uncovered,hit.put()));require(name(hit.get())==chosen->text,"Moving controls back did not restore the word's reading target.");
            std::puts("{\"event\":\"native_publication_geometry\",\"passed\":true,\"mode_noop\":true,\"mode_round_trip\":true,\"clip_noop\":true,\"moved_close_readable\":true,\"word_restored\":true}");
        }
        require(points>0,"No source-positioned reading targets tested.");
        if(horizontal)require(points==8,"Not every horizontal fixture word was tested.");
        std::printf("{\"event\":\"native_app_overlay\",\"passed\":true,\"word_points\":%u,\"paragraphs\":%zu,\"silent_points\":%u,\"silent_text_in_name\":%u,\"horizontal_order\":%s}\n",
                    points,blocks.size(),silent_points,silent_text_in_name,horizontal?"true":"false");return 0;
    }catch(const winrt::hresult_error& e){std::printf("{\"event\":\"native_app_probe\",\"passed\":false,\"hresult\":%u}\n",static_cast<unsigned>(static_cast<HRESULT>(e.code())));return 1;}
    catch(const Failure& e){std::printf("{\"event\":\"native_app_probe\",\"passed\":false,\"check_line\":%u}\n",e.line);return 1;}
    catch(...){std::puts("{\"event\":\"native_app_probe\",\"passed\":false}");return 1;}
}
